//===- JumpTableEnhancedTests.cpp - Enhanced jump-table tests -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Cross-architecture tests validating jump-table resolution enhancements:
///   - alignment-aware sanity checks (ARM/AArch64 vs x86)
///   - multi-stage recovery
///   - nested switch recovery
///   - offset-base normalization
///   - dense/large table handling
///
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/llvm/resolve/MedLLVMScalarProof.h"
#include "../../../lib/ir/low/jumptable/JumpTableResolverDetail.h"
#include "../../LLVMHostFixture.h"
#include "NeverDLiftFixture.h"
#include "PipelineLowIRDetail.h"

#include "neverd/Limits.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <optional>
#include <set>

static std::string llvmFunctionBody(const std::string &IR,
                                    const std::string &Name) {
  std::string::size_type Begin = IR.find("@" + Name + "(");
  if (Begin == std::string::npos)
    return {};
  Begin = IR.rfind("define ", Begin);
  if (Begin == std::string::npos)
    return {};
  std::string::size_type End = IR.find("\n}", Begin);
  return End == std::string::npos ? IR.substr(Begin)
                                  : IR.substr(Begin, End + 2 - Begin);
}

/// How many switches of the LLVM text \p Body recover a table.  A dispatch by
/// value compares the jump's target with the labels it may reach and traps on
/// any other value; the emitter marks its switch after the case list.
static size_t recoveredSwitchCount(const std::string &Body) {
  size_t Count = 0;
  for (std::string::size_type At = Body.find("switch i");
       At != std::string::npos; At = Body.find("switch i", At + 1)) {
    const std::string::size_type Close = Body.find(']', At);
    const std::string::size_type End =
        Close == std::string::npos ? Close : Body.find('\n', Close);
    if (Close == std::string::npos ||
        Body.substr(Close, End == std::string::npos ? End : End - Close)
                .find("!neverd.value-dispatch") == std::string::npos)
      ++Count;
  }
  return Count;
}

/// The same for the HighIR text \p Body, where a dispatch by value has the
/// jump to no address as its default.
static size_t recoveredHighSwitchCount(const std::string &Body) {
  static constexpr char Default[] = "default:";
  static constexpr char NoAddress[] = "goto 0xFFFFFFFFFFFFFFFF;";
  size_t Count = 0;
  for (std::string::size_type At = Body.find("switch");
       At != std::string::npos;) {
    const std::string::size_type Next = Body.find("switch", At + 1);
    const std::string Text =
        Body.substr(At, Next == std::string::npos ? Next : Next - At);
    std::string::size_type Arm = Text.find(Default);
    if (Arm != std::string::npos)
      Arm = Text.find_first_not_of(" \t\r\n", Arm + sizeof(Default) - 1);
    if (Arm == std::string::npos ||
        Text.compare(Arm, sizeof(NoAddress) - 1, NoAddress) != 0)
      ++Count;
    At = Next;
  }
  return Count;
}

/// Whether no table proved a successor of \p Block: it has none, or the jump
/// that ends it is a dispatch by value.
static bool hasNoProvedSuccessor(const neverd::LowFunc &Low,
                                 const neverd::LowBlock &Block) {
  if (Block.Succs.empty())
    return true;
  return !Block.Ops.empty() &&
         std::any_of(Low.ValueDispatches.begin(), Low.ValueDispatches.end(),
                     [&](const neverd::JumpTable &Dispatch) {
                       return Dispatch.InsnAddr == Block.Ops.back().Addr;
                     });
}

struct DirectPipelineRun {
  std::unique_ptr<llvm::LLVMContext> Context;
  neverd::PipelineResult Result;
  std::string LLVMIR;
};

static DirectPipelineRun
runPipelineWithEvidenceBudget(const neverd::BinaryImage &Image, size_t Budget) {
  DirectPipelineRun Run;
  Run.Context = std::make_unique<llvm::LLVMContext>();
  neverd::PipelineOptions Options;
  Options.LiftMode = true;
  Options.NoOpt = true;
  Options.EmitDumpOutput = false;
  Options.JumpTableEvidenceBudgetForTesting = Budget;
  neverd::Pipeline Pipeline;
  Run.Result = Pipeline.run(Image, *Run.Context, Options);
  if (Run.Result.LlvmModule) {
    llvm::raw_string_ostream OS(Run.LLVMIR);
    Run.Result.LlvmModule->print(OS, nullptr);
  }
  return Run;
}

// The pointer fields a module's initializers hold.
static size_t pointerFields(const std::string &IR) {
  size_t Count = 0;
  for (size_t At = IR.find("ptrtoint (ptr"); At != std::string::npos;
       At = IR.find("ptrtoint (ptr", At + 1))
    ++Count;
  return Count;
}

static const neverd::LowFunc *
findLowFunction(const neverd::PipelineResult &Result, const std::string &Name) {
  auto It = std::find_if(
      Result.LowFuncs.begin(), Result.LowFuncs.end(),
      [&](const neverd::LowFunc &Function) { return Function.Name == Name; });
  return It == Result.LowFuncs.end() ? nullptr : &*It;
}

static bool lowFunctionHasOpcode(const neverd::LowFunc &Function,
                                 neverd::NdOp Opcode) {
  for (const neverd::LowBlock &Block : Function.Blocks)
    if (std::any_of(
            Block.Ops.begin(), Block.Ops.end(),
            [&](const neverd::LowOp &Op) { return Op.Opcode == Opcode; }))
      return true;
  return false;
}

static bool lowFunctionHasIntrinsic(const neverd::LowFunc &Function,
                                    neverd::Intrinsic IntrinsicId) {
  for (const neverd::LowBlock &Block : Function.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Opcode == neverd::NdOp::INTRINSIC && Op.NumInputs >= 1 &&
          Op.Inputs[0].isConst() &&
          Op.Inputs[0].Offset == static_cast<uint64_t>(IntrinsicId))
        return true;
  return false;
}

static const neverd::LowOp *findExactLowOp(const neverd::LowFunc &Function,
                                           neverd::va_t Address, int Sequence,
                                           neverd::NdOp Opcode) {
  const neverd::LowOp *Match = nullptr;
  for (const neverd::LowBlock &Block : Function.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Addr == Address && Op.Seq == Sequence && Op.Opcode == Opcode) {
        if (Match)
          return nullptr;
        Match = &Op;
      }
  return Match;
}

static std::optional<std::string>
llvmSwitchConditionToken(const std::string &Body) {
  const std::string::size_type Switch = Body.find("switch i");
  if (Switch == std::string::npos)
    return std::nullopt;
  const std::string::size_type Percent = Body.find('%', Switch);
  if (Percent == std::string::npos)
    return std::nullopt;
  std::string::size_type End = Percent + 1;
  while (End < Body.size() &&
         (std::isalnum(static_cast<unsigned char>(Body[End])) ||
          Body[End] == '_' || Body[End] == '.'))
    ++End;
  return Body.substr(Percent, End - Percent);
}

static bool llvmHasSwitchCase(const std::string &Body, uint64_t Label) {
  const std::string Suffix = " " + std::to_string(Label) + ", label";
  for (const char *Width : {"i8", "i16", "i32", "i64"})
    if (Body.find(std::string(Width) + Suffix) != std::string::npos)
      return true;
  return false;
}

static bool llvmSSAValueDependsOn(const std::string &Body,
                                  const std::string &Value,
                                  const std::string &Needle) {
  std::set<std::string> Active;
  std::function<bool(const std::string &)> Visit =
      [&](const std::string &Current) -> bool {
    if (Current == Needle)
      return true;
    if (Current.empty() || Current[0] != '%' || !Active.insert(Current).second)
      return false;

    const std::string DefinitionNeedle = "\n  " + Current + " = ";
    const std::string::size_type Definition = Body.find(DefinitionNeedle);
    if (Definition == std::string::npos) {
      Active.erase(Current);
      return false;
    }
    const std::string::size_type LineEnd = Body.find('\n', Definition + 1);
    const std::string Line = Body.substr(
        Definition, LineEnd == std::string::npos ? std::string::npos
                                                 : LineEnd - Definition);
    for (std::string::size_type Pos = Line.find('%'); Pos != std::string::npos;
         Pos = Line.find('%', Pos + 1)) {
      std::string::size_type End = Pos + 1;
      while (End < Line.size() &&
             (std::isalnum(static_cast<unsigned char>(Line[End])) ||
              Line[End] == '_' || Line[End] == '.'))
        ++End;
      if (Visit(Line.substr(Pos, End - Pos))) {
        Active.erase(Current);
        return true;
      }
      Pos = End - 1;
    }
    Active.erase(Current);
    return false;
  };
  return Visit(Value);
}

static bool llvmSSAValueDependencyContains(const std::string &Body,
                                           const std::string &Value,
                                           const std::string &First,
                                           const std::string &Second) {
  std::set<std::string> Seen;
  std::function<bool(const std::string &)> Visit =
      [&](const std::string &Current) -> bool {
    if (Current.empty() || Current[0] != '%' || !Seen.insert(Current).second)
      return false;
    const std::string DefinitionNeedle = "\n  " + Current + " = ";
    const std::string::size_type Definition = Body.find(DefinitionNeedle);
    if (Definition == std::string::npos)
      return false;
    const std::string::size_type LineEnd = Body.find('\n', Definition + 1);
    const std::string Line = Body.substr(
        Definition, LineEnd == std::string::npos ? std::string::npos
                                                 : LineEnd - Definition);
    if (Line.find(First) != std::string::npos &&
        Line.find(Second) != std::string::npos)
      return true;
    for (std::string::size_type Pos = Line.find('%'); Pos != std::string::npos;
         Pos = Line.find('%', Pos + 1)) {
      std::string::size_type End = Pos + 1;
      while (End < Line.size() &&
             (std::isalnum(static_cast<unsigned char>(Line[End])) ||
              Line[End] == '_' || Line[End] == '.'))
        ++End;
      if (Visit(Line.substr(Pos, End - Pos)))
        return true;
      Pos = End - 1;
    }
    return false;
  };
  return Visit(Value);
}

TEST(JumpTableHighSelector, MissingExactSelectorRemainsAnUnresolvedGoto) {
  neverd::MedFunc Med;
  Med.Entry = 0x100;
  Med.Name = "missing_exact_jump_table_selector";

  neverd::MedVar Target;
  Target.Kind = neverd::MedVar::Reg;
  Target.TheArch = neverd::Arch::X64;
  Target.Id = 1;
  Target.SSAVer = 1;
  Target.RegOff = 0;
  Target.Size = 8;

  neverd::MedBlock Dispatch;
  Dispatch.Id = 0;
  Dispatch.StartAddr = 0x100;
  Dispatch.EndAddr = 0x101;
  Dispatch.Succs = {1, 2};
  neverd::MedOp Branch;
  Branch.Opcode = neverd::NdOp::INDIR_BR;
  Branch.Addr = 0x100;
  Branch.addInput(Target);
  Dispatch.Ops.push_back(Branch);

  auto makeReturnBlock = [](int Id, neverd::va_t Addr, uint64_t Value) {
    neverd::MedBlock Block;
    Block.Id = Id;
    Block.StartAddr = Addr;
    Block.EndAddr = Addr + 1;
    Block.Preds = {0};
    neverd::MedOp Ret;
    Ret.Opcode = neverd::NdOp::RETURN;
    Ret.Addr = Addr;
    Ret.addInput(neverd::MedVar::makeConst(Value, 4));
    Block.Ops.push_back(Ret);
    return Block;
  };
  Med.Blocks = {std::move(Dispatch), makeReturnBlock(1, 0x200, 1),
                makeReturnBlock(2, 0x300, 2)};

  neverd::JumpTable JT;
  JT.InsnAddr = 0x100;
  JT.Targets = {0x200, 0x300};
  neverd::MedToHighConverter Converter;
  Med.JumpTables = {JT};
  const neverd::HighFunc High = Converter.convert(Med, neverd::Arch::X64);

  EXPECT_TRUE(std::none_of(High.Body.begin(), High.Body.end(),
                           [](const neverd::HighStmt &Stmt) {
                             return Stmt.Kind == neverd::StmtKind::Switch;
                           }));
  EXPECT_TRUE(std::any_of(High.Body.begin(), High.Body.end(),
                          [](const neverd::HighStmt &Stmt) {
                            return Stmt.Kind == neverd::StmtKind::Goto &&
                                   Stmt.GotoTarget == neverd::InvalidVA;
                          }));
}

//===----------------------------------------------------------------------===//
// i386
//===----------------------------------------------------------------------===//

class JTE_X86_32 : public NeverDLiftTest {
protected:
  void expectBiasedSelectArmUsesItsOwner(const fs::path &Source,
                                         const fs::path &Object, bool PIC);
};

// A guard over the final index has already accounted for subtraction and
// shifting. Applying source-label normalization again truncates live cases.
TEST_F(JTE_X86_32, NormalizedGuardKeepsEveryProvenTableSlot) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Clang unavailable";
  for (unsigned Shift : {0u, 1u}) {
    SCOPED_TRACE(Shift);
    const fs::path Source = tmpFile("normalized_guard.s");
    const fs::path Object = tmpFile("normalized_guard.o");
    {
      std::ofstream File(Source);
      File << R"(.text
.globl normalized_guard
.type normalized_guard,@function
normalized_guard:
  movl 4(%esp), %eax
  subl $1, %eax
)";
      if (Shift)
        File << "  shrl $1, %eax\n";
      File << R"(  cmpl $4, %eax
  ja default_case
  jmp *case_table(,%eax,4)
default_case:
  movl $-1, %eax
  ret
)";
      for (unsigned Case = 0; Case != 5; ++Case)
        File << "case" << Case << ":\n  movl $" << 11 + Case
             << ", %eax\n  ret\n";
      File << ".size normalized_guard, .-normalized_guard\n"
              ".section .rodata\n.p2align 2\ncase_table:\n";
      for (unsigned Case = 0; Case != 5; ++Case)
        File << "  .long case" << Case << "\n";
    }
    auto Compiled =
        exec(NEVERD_TEST_CLANG, {"-target", "i386-linux-gnu", "-c",
                                 Source.string(), "-o", Object.string()});
    ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
    auto ImageOrErr = neverd::loadBinary(Object);
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    const auto &Image = *ImageOrErr;
    const auto *Function = Image.findSymbol("normalized_guard");
    ASSERT_NE(Function, nullptr);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    const auto &Table = Low.JumpTables.front();
    ASSERT_EQ(Table.Targets.size(), 5u);
    for (unsigned Case = 0; Case != 5; ++Case) {
      const auto *Label = Image.findSymbol("case" + std::to_string(Case));
      ASSERT_NE(Label, nullptr);
      EXPECT_EQ(Table.Targets[Case], Label->Addr);
    }
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  }
}

static fs::path frameLaneX86Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_frame_lane32.o";
}

static fs::path i386GOTPCModelObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_gotpc_model.o";
}

static fs::path i386GOTOFFStageAbortObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_gotoff_stage_abort.o";
}

static fs::path i386GOTPCThunkObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_gotpc_thunk.o";
}

static fs::path i386GOTOFFForcepeelObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_gotoff_forcepeel.o";
}

static fs::path i386GOTOFFStackGroupObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_gotoff_stack_group.o";
}

static fs::path i386RelocationWriterFootprintObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_relocation_writer_footprint.o";
}

static fs::path i386StackPICObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_stack_loc8_pic.o";
}

static fs::path i386AdjacentTwoTableObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_adjacent_twotable.o";
}

static fs::path i386AdjacentFunctionPointerObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_adjacent_function_pointer_runs.o";
}

static neverd::LowFunc buildI386AdjacentTwoTable(
    neverd::BinaryImage &Image, size_t Budget = 0, size_t *Published = nullptr,
    const std::set<neverd::va_t> *ProtectedSlots = nullptr,
    const char *Name = "x86tt_twomachine") {
  const neverd::Symbol *Function = Image.findSymbol(Name);
  if (!Function)
    return {};
  neverd::Decoder Decoder;
  if (!Decoder.init(Image.Arch, Image.Mode))
    return {};
  neverd::CFGBuilder Builder;
  if (Budget != 0)
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
  if (ProtectedSlots)
    Builder.setProtectedJumpTableRelocationSlots(ProtectedSlots);
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  if (Published)
    *Published =
        Builder.jumpTableGroupLifecycleStateForTesting().PublishedMemberCount;
  return Low;
}

static size_t
countI386AdjacentTwoTableIndirectBranches(const neverd::LowFunc &Low) {
  size_t Count = 0;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      Count += Op.Opcode == neverd::NdOp::INDIR_BR;
  return Count;
}

TEST_F(JTE_X86_32, ScalarLaneThroughPointerTableSeesThroughWidenedAddress) {
  // i386 loads `tp[k]` through a zero-extended 32-bit address.  The loaded
  // integer feeds the next `tabs[acc % 3]` index, so the index is an offset
  // only once every array that `tabs` names is proven immutable scalar data.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Clang unavailable";
  const fs::path Source = tmpFile("pointer_table_lane.c");
  const fs::path Object = tmpFile("pointer_table_lane.o");
  {
    std::ofstream File(Source);
    File << R"(
int pointer_table_lane(int input) {
  static const int a[8] = {11, 22, 33, 44, 55, 66, 77, 88};
  static const int b[8] = {2, 3, 5, 7, 11, 13, 17, 19};
  static const int c[8] = {101, 202, 303, 404, 505, 606, 707, 808};
  static const int *const tabs[3] = {a, b, c};
  unsigned acc = (unsigned)input;
  for (int i = 0; i < 96; ++i) {
    const int *tp = tabs[acc % 3u];
    acc = acc * 131u + (unsigned)tp[(acc >> 2) & 7u] + (unsigned)i;
  }
  return (int)acc;
}
)";
  }
  auto Compiled = exec(NEVERD_TEST_CLANG,
                       {"-target", "i386-linux-gnu", "-march=pentium4", "-O2",
                        "-fPIC", "-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  auto &Image = *ImageOrErr;
  ASSERT_EQ(Image.DataPtrRelocSlots.size(), 3u);
  auto Valid = runPipelineWithEvidenceBudget(Image, 256);
  ASSERT_TRUE(Valid.Result.Success) << Valid.Result.Error;

  // Without its relocation a slot holds only the word the file stores, as
  // any unrelocated data word does. The lift keeps that word, and only the
  // two relocated slots still name their arrays.
  const uint64_t MissingSlot = *Image.DataPtrRelocSlots.begin();
  Image.DataPtrRelocSlots.erase(MissingSlot);
  auto Incomplete = runPipelineWithEvidenceBudget(Image, 256);
  ASSERT_TRUE(Incomplete.Result.Success) << Incomplete.Result.Error;
  EXPECT_EQ(pointerFields(Incomplete.LLVMIR) + 1, pointerFields(Valid.LLVMIR))
      << Incomplete.LLVMIR;
  Image.DataPtrRelocSlots.insert(MissingSlot);

  Image.CodePtrRelocSlots.insert(MissingSlot);
  auto Conflicting = runPipelineWithEvidenceBudget(Image, 256);
  EXPECT_FALSE(Conflicting.Result.Success)
      << "a conflicting code/data slot cannot certify scalar array data";
}

TEST_F(JTE_X86_32, IndirectCallThroughSelectedFunctionTableSeesWidenedAddress) {
  // `T = cond ? fa : fb; T[k](x)` indexes one of two function-pointer tables
  // through a zero-extended 32-bit address.  The call target's slot domain
  // is complete only when both tables' relocation slots are code pointers.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Clang unavailable";
  const fs::path Source = tmpFile("selected_function_table.c");
  const fs::path Object = tmpFile("selected_function_table.o");
  {
    std::ofstream File(Source);
    File << R"(
static int a0(int x) { return x + 11; }
static int a1(int x) { return x * 5; }
static int b0(int x) { return x - 7; }
static int b1(int x) { return x * 9 + 2; }
static int (*const fa[2])(int) = {a0, a1};
static int (*const fb[2])(int) = {b0, b1};
int selected_function_table(int input) {
  unsigned s = (unsigned)input, h = 0;
  for (int i = 0; i < 64; ++i) {
    s = s * 1103515245u + 12345u;
    int (*const *table)(int) = ((s >> 4) & 1u) ? fa : fb;
    h = h * 131u + (unsigned)table[(s >> 7) & 1u]((int)(s >> 3));
  }
  return (int)h;
}
)";
  }
  auto Compiled = exec(NEVERD_TEST_CLANG,
                       {"-target", "i386-linux-gnu", "-march=pentium4", "-O2",
                        "-fPIC", "-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  auto &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 4u);
  auto Valid = runPipelineWithEvidenceBudget(Image, 256);
  ASSERT_TRUE(Valid.Result.Success) << Valid.Result.Error;

  const uint64_t MissingSlot = *Image.CodePtrRelocSlots.rbegin();
  Image.CodePtrRelocSlots.erase(MissingSlot);
  auto Incomplete = runPipelineWithEvidenceBudget(Image, 256);
  EXPECT_FALSE(Incomplete.Result.Success)
      << "a table slot without a code-pointer relocation is unproved";

  Image.DataPtrRelocSlots.insert(MissingSlot);
  auto Mixed = runPipelineWithEvidenceBudget(Image, 256);
  EXPECT_FALSE(Mixed.Result.Success)
      << "a data-pointer slot cannot supply an indirect-call target";
}

// Force the two address arms of t[(j + 5) % 13], independently of
// the fixture compiler's optimization choices. The second arm carries a
// negative relocation addend and must remain tied to the table's owner.
static const char *const BiasedSelectArmAssembly = R"(
.text
.globl biased_select_arm
.type biased_select_arm,@function
biased_select_arm:
  movl 4(%esp), %eax
  andl $15, %eax
#ifdef PIC_FORM
  calll 1f
1:
  popl %ecx
  addl $_GLOBAL_OFFSET_TABLE_+(.-1b), %ecx
  leal .Ltable@GOTOFF+20(%ecx,%eax,4), %edx
  leal .Ltable@GOTOFF-32(%ecx,%eax,4), %ecx
#else
  leal .Ltable+20(,%eax,4), %edx
  leal .Ltable-32(,%eax,4), %ecx
#endif
  cmpl $8, %eax
  cmovbl %edx, %ecx
  movl (%ecx), %eax
  retl
.size biased_select_arm, .-biased_select_arm

.section .rodata,"a",@progbits
.type .Ltable,@object
.Ltable:
  .long 2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41
.size .Ltable, .-.Ltable
.section .note.GNU-stack,"",@progbits
)";

void JTE_X86_32::expectBiasedSelectArmUsesItsOwner(const fs::path &Source,
                                                   const fs::path &Object,
                                                   bool PIC) {
  {
    std::ofstream File(Source);
    File << BiasedSelectArmAssembly;
  }
  std::vector<std::string> Args{"-target", "i386-linux-gnu", "-c", "-Wa,-L"};
  if (PIC)
    Args.push_back("-DPIC_FORM");
  Args.insert(Args.end(), {Source.string(), "-o", Object.string()});
  const auto Assembled = exec(NEVERD_TEST_CLANG, Args);
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  auto &Image = *ImageOrErr;
  ASSERT_EQ(Image.RodataAnchorSeg.size(), 1u)
      << "expected exactly one select arm biased before the table";
  auto Anchored = runPipelineWithEvidenceBudget(Image, 256);
  ASSERT_TRUE(Anchored.Result.Success) << Anchored.Result.Error;
  ASSERT_NE(Anchored.Result.LlvmModule, nullptr);
  const auto &Module = *Anchored.Result.LlvmModule;
  const auto *Function = Module.getFunction("biased_select_arm");
  ASSERT_NE(Function, nullptr);
  const auto &Layout = Module.getDataLayout();
  auto isAnchoredArm = [&](const llvm::Value *Arm) {
    llvm::SmallVector<const llvm::Value *, 16> Pending{Arm};
    llvm::SmallPtrSet<const llvm::Value *, 16> Seen;
    while (!Pending.empty()) {
      const auto *Value = Pending.pop_back_val();
      if (!Seen.insert(Value).second)
        continue;
      if (const auto *GEP = llvm::dyn_cast<llvm::GEPOperator>(Value)) {
        const auto *Global = llvm::dyn_cast<llvm::GlobalVariable>(
            GEP->getPointerOperand()->stripPointerCasts());
        llvm::APInt Offset(
            Layout.getIndexSizeInBits(GEP->getPointerAddressSpace()), 0);
        if (Global && Global->getName().ends_with(".rodata") &&
            GEP->accumulateConstantOffset(Layout, Offset) &&
            Offset.getSExtValue() == -32)
          return true;
      }
      if (llvm::isa<llvm::CastInst, llvm::BinaryOperator, llvm::ConstantExpr>(
              Value))
        for (const auto &Operand : llvm::cast<llvm::User>(Value)->operands())
          Pending.push_back(Operand.get());
    }
    return false;
  };
  bool HasAnchoredSelectArm = false;
  for (const auto &Block : *Function)
    for (const auto &Instruction : Block)
      if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(&Instruction))
        HasAnchoredSelectArm |= isAnchoredArm(Select->getTrueValue()) ||
                                isAnchoredArm(Select->getFalseValue());
  EXPECT_TRUE(HasAnchoredSelectArm)
      << "the biased arm must be rebuilt from its owner\n"
      << Anchored.LLVMIR;
}

TEST_F(JTE_X86_32, SelectArmBiasedBeforeItsTableKeepsTheAnchoredOwner) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Clang unavailable";
  expectBiasedSelectArmUsesItsOwner(tmpFile("biased_select_arm.S"),
                                    tmpFile("biased_select_arm.o"), true);
}

TEST_F(JTE_X86_32, AbsoluteSelectArmBiasedBeforeItsTableKeepsTheOwner) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Clang unavailable";
  expectBiasedSelectArmUsesItsOwner(tmpFile("absolute_biased_select_arm.S"),
                                    tmpFile("absolute_biased_select_arm.o"),
                                    false);
}

TEST_F(JTE_X86_32, SpilledGOTBaseSurvivesFloatingMemoryOperands) {
  // At -O0 the GOT base is spilled to the frame, and SSE arithmetic reads its
  // operands from frame slots (`addss -0x54(%ebp), %xmm0`).  Such a memory
  // operand writes no slot, so the reloaded base still addresses the constant
  // pool.
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Clang unavailable";
  const fs::path Source = tmpFile("spilled_got_float.c");
  const fs::path Object = tmpFile("spilled_got_float.o");
  {
    std::ofstream File(Source);
    File << R"(
int spilled_got_float(int input) {
  unsigned h = (unsigned)input;
  float buf[16];
  for (int j = 0; j < 16; j++) {
    h = h * 1103515245u + 12345u;
    buf[j] = (float)((int)(h & 0xffffu) - 0x8000);
  }
  float sum = 0.0f, mn = buf[0], mx = buf[0];
  for (int j = 0; j < 16; j++) {
    sum += buf[j] * 0.5f;
    if (buf[j] < mn)
      mn = buf[j];
    if (buf[j] > mx)
      mx = buf[j];
  }
  return (int)(sum + mn + mx);
}
)";
  }
  auto Compiled = exec(NEVERD_TEST_CLANG,
                       {"-target", "i386-linux-gnu", "-march=pentium4", "-O0",
                        "-fPIC", "-c", Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  auto Lifted = runPipelineWithEvidenceBudget(*ImageOrErr, 256);
  EXPECT_TRUE(Lifted.Result.Success) << Lifted.Result.Error;
}

static neverd::LowFunc buildI386RingSpill(unsigned RingMask) {
  auto ImageOrErr = neverd::loadBinary(
      fs::path(TEST_OBJ_DIR) /
      ("test_i386_ring_spill_" + std::to_string(RingMask) + ".o"));
  if (!ImageOrErr) {
    ADD_FAILURE() << llvm::toString(ImageOrErr.takeError());
    return {};
  }
  const neverd::Symbol *Function = ImageOrErr->findSymbol("i386_ring_spill");
  neverd::Decoder Decoder;
  if (!Function || !Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode)) {
    ADD_FAILURE() << "i386_ring_spill cannot be decoded";
    return {};
  }
  neverd::CFGBuilder Builder;
  return Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
}

TEST_F(JTE_X86_32, MaskedRingStoreLeavesTheSpilledGOTBase) {
  // `movb %bl, 0x10(%esp,%edx,1)` with edx = x & 15 writes 0x10..0x1f; the
  // GOT base spilled at 0x20 reaches its reload, so the table resolves.
  const neverd::LowFunc Low = buildI386RingSpill(15);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 4u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_32, WiderRingStoreMayOverwriteTheSpilledGOTBase) {
  // With edx = x & 31 the same write may cover 0x20, so the reload no longer
  // proves the GOT base and the dispatch stays unresolved.
  const neverd::LowFunc Low = buildI386RingSpill(31);
  EXPECT_TRUE(Low.JumpTables.empty());
}

static neverd::LowFunc buildI386RingSpill(unsigned RingMask,
                                          unsigned AlignedClear) {
  auto ImageOrErr =
      neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                         ("test_i386_ring_spill_" + std::to_string(RingMask) +
                          "_clear" + std::to_string(AlignedClear) + ".o"));
  if (!ImageOrErr) {
    ADD_FAILURE() << llvm::toString(ImageOrErr.takeError());
    return {};
  }
  const neverd::Symbol *Function = ImageOrErr->findSymbol("i386_ring_spill");
  neverd::Decoder Decoder;
  if (!Function || !Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode)) {
    ADD_FAILURE() << "i386_ring_spill cannot be decoded";
    return {};
  }
  neverd::CFGBuilder Builder;
  return Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
}

TEST_F(JTE_X86_32, AlignmentCheckBeforeAPeeledRingStoreKeepsItsIndexBound) {
  // `and $15, %edx; movaps %xmm0, 0x10(%esp); mov %esi, 0x20(%esp);
  // movb %bl, 0x10(%esp,%edx,1)`: the movaps only checks its address, so the
  // index it follows still reaches the ring store masked, and the store
  // misses the GOT base spilled at 0x20 (x86o64_megamix's entry block).
  const neverd::LowFunc Low = buildI386RingSpill(15, 1);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 4u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_32, AlignmentCheckBetweenASpillAndItsReloadWritesNoFrameCell) {
  // The loop clears the ring with `movaps %xmm0, 0x10(%esp)` between the
  // spill of the GOT base and each reload.  The check stores nothing.
  const neverd::LowFunc Low = buildI386RingSpill(15, 2);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 4u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_32, AlignmentChecksDoNotNarrowAWiderRingStore) {
  // With edx = x & 31 the ring store may still cover the spill at 0x20.
  for (unsigned AlignedClear : {1u, 2u}) {
    SCOPED_TRACE(AlignedClear);
    EXPECT_TRUE(buildI386RingSpill(31, AlignedClear).JumpTables.empty());
  }
}

static neverd::LowFunc buildI386ForeignStore(const char *Name) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_jumptable_foreign_store_i386.o");
  if (!ImageOrErr) {
    ADD_FAILURE() << llvm::toString(ImageOrErr.takeError());
    return {};
  }
  const neverd::Symbol *Function = ImageOrErr->findSymbol(Name);
  neverd::Decoder Decoder;
  if (!Function || !Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode)) {
    ADD_FAILURE() << Name << " cannot be decoded";
    return {};
  }
  neverd::CFGBuilder Builder;
  return Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
}

TEST_F(JTE_X86_32, StoresThroughForeignPointersLeaveTheSpilledGOTBase) {
  // Every iteration reloads the GOT base the prologue spilled.  The cases
  // store through a loaded pointer or a global's GOT slot; no frame address
  // escapes, so neither store can name the spill.
  for (const char *Name :
       {"jt_i386_foreign_store_loop", "jt_i386_global_store_loop"}) {
    SCOPED_TRACE(Name);
    const neverd::LowFunc Low = buildI386ForeignStore(Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_EQ(Low.JumpTables.front().Targets.size(), 8u);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  }
}

TEST_F(JTE_X86_32, EscapedFrameAddressKeepsForeignStoresOpaque) {
  // A variable element address escapes to memory and the cases store through
  // the pointer read back, which may name the spill.
  const neverd::LowFunc Low =
      buildI386ForeignStore("jt_i386_escaped_frame_loop");
  EXPECT_TRUE(Low.JumpTables.empty());
}

TEST_F(JTE_X86_32, UnboundedFrameIndexStoreMayOverwriteTheSpilledGOTBase) {
  // No frame address escapes, but `cells[k] = 2` forms its address from the
  // frame with an index nothing bounds, so it may name the spill.
  const neverd::LowFunc Low = buildI386ForeignStore("jt_i386_frame_index_loop");
  EXPECT_TRUE(Low.JumpTables.empty());
}

TEST_F(JTE_X86_32, DynamicStackStoreMayOverwriteTheSpilledGOTBase) {
  // After `sub %ecx, %esp` the stack pointer has no canonical offset, but an
  // address formed from it still lies in this frame and may name the spill.
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_jumptable_dynamic_stack_i386.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::Symbol *Function =
      ImageOrErr->findSymbol("jt_i386_dynamic_stack_store");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.hasCompleteInstructionLift());
  EXPECT_TRUE(Low.JumpTables.empty());
}

static neverd::LowFunc buildI386Function(const char *Object, const char *Name) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) / Object);
  if (!ImageOrErr) {
    ADD_FAILURE() << llvm::toString(ImageOrErr.takeError());
    return {};
  }
  const neverd::Symbol *Function = ImageOrErr->findSymbol(Name);
  neverd::Decoder Decoder;
  if (!Function || !Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode)) {
    ADD_FAILURE() << Name << " cannot be decoded";
    return {};
  }
  neverd::CFGBuilder Builder;
  return Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
}

TEST_F(JTE_X86_32, RealignedFrameKeepsItsSpilledGOTBase) {
  // `and $-16, %esp` (`$-4` in the leaf) anchors the frame: the GOT spill and
  // its reload are the same cell of the aligned frame, which no escape or
  // store reaches.
  const neverd::LowFunc Low = buildI386Function(
      "test_jumptable_realigned_frame_i386.o", "jt_i386_realigned_loop");
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_32, UnknownCalleeCleanupCannotPreserveAnAlignedSpill) {
  // The C source has declarations, but this object supplies no corresponding
  // ABI receipt to the resolver. Its unknown external calls can change ESP;
  // the earlier alignment cannot prove a later ESP-relative reload.
  const neverd::LowFunc Low = buildI386Function(
      "test_jumptable_realigned_frame_i386.o", "jt_i386_realigned_lexer");
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(
      std::any_of(Low.Blocks.begin(), Low.Blocks.end(), [](const auto &B) {
        return std::any_of(B.Ops.begin(), B.Ops.end(), [](const auto &Op) {
          return Op.Opcode == neverd::NdOp::INDIR_BR ||
                 Op.Opcode == neverd::NdOp::INDIR_CALL;
        });
      }));
}

TEST_F(JTE_X86_32, StoreAboveTheAlignedFrameLeavesItsSpill) {
  // 8(%ebp), the incoming argument, lies above every cell the aligned frame
  // may hold, so the store cannot reach the spill at 8(%esp).
  const neverd::LowFunc Low = buildI386Function(
      "test_jumptable_realigned_alias_i386.o", "jt_i386_realigned_arg_store");
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 4u);
}

TEST_F(JTE_X86_32, StoreWithinTheAlignmentSlackMayOverwriteTheSpill) {
  // -12(%ebp) may be the very cell 8(%esp) names, depending on the alignment
  // the caller left.
  const neverd::LowFunc Low = buildI386Function(
      "test_jumptable_realigned_alias_i386.o", "jt_i386_realigned_alias_store");
  EXPECT_TRUE(Low.hasCompleteInstructionLift());
  EXPECT_TRUE(Low.JumpTables.empty());
}

TEST_F(JTE_X86_32, O0ThreeSwitchLoopsReuseCanonicalFrameSpill) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_i386_three_switch_loops.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("i386_three_switch_loops");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.hasCompleteInstructionLift());
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  ASSERT_EQ(Low.JumpTables.size(), 3u);
  std::set<neverd::va_t> StorageBases;
  for (const neverd::JumpTable &Table : Low.JumpTables) {
    EXPECT_EQ(Table.Targets.size(), 5u);
    EXPECT_TRUE(StorageBases.insert(Table.BaseAddr).second);
  }
  EXPECT_EQ(
      Builder.jumpTableGroupLifecycleStateForTesting().PublishedMemberCount,
      3u);
}

TEST_F(JTE_X86_32, O0ThreeSwitchLoopsRemainOpaqueOnIncompleteModelProof) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_i386_three_switch_loops.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("i386_three_switch_loops");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  Builder.setI386GOTOFFProposalEvidenceBudgetForTesting(1);
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.hasCompleteInstructionLift());
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 3u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 3u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_32, ThreeAdjacentGOTOFFRunsProveAllSixExactConsumers) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_i386_three_switch_loops_o2.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 15u);
  const neverd::va_t Begin = *Image.CodePtrRelocSlots.begin();
  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(
      Image, 0, &Published, nullptr, "i386_three_switch_loops");
  EXPECT_TRUE(Low.hasCompleteInstructionLift());
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  ASSERT_EQ(Low.JumpTables.size(), 6u);
  EXPECT_EQ(Published, 6u);
  std::map<neverd::va_t, size_t> Consumers;
  std::set<neverd::va_t> Suppressible;
  for (const neverd::JumpTable &Table : Low.JumpTables) {
    ASSERT_TRUE(Table.HasBaseAddr);
    ASSERT_TRUE(Table.HasDispatchSlotMap);
    ASSERT_GE(Table.BaseAddr, Begin);
    ASSERT_LT(Table.BaseAddr, Begin + 60u);
    ASSERT_EQ((Table.BaseAddr - Begin) % 20u, 0u);
    ++Consumers[Table.BaseAddr];
    ASSERT_EQ(Table.SlotIndices.size(), Table.Targets.size());
    ASSERT_FALSE(Table.Targets.empty());
    for (size_t I = 0; I < Table.Targets.size(); ++I) {
      ASSERT_LT(Table.SlotIndices[I], 5u);
      const uint8_t *Bytes =
          Image.readVA(Table.BaseAddr + 4u * Table.SlotIndices[I], 4);
      ASSERT_NE(Bytes, nullptr);
      uint32_t Target = 0;
      std::memcpy(&Target, Bytes, sizeof(Target));
      EXPECT_EQ(Table.Targets[I], Target);
    }
    for (neverd::va_t Slot : Table.SuppressibleRelocationSlots) {
      EXPECT_GE(Slot, Table.BaseAddr);
      EXPECT_LT(Slot, Table.BaseAddr + 20u);
      Suppressible.insert(Slot);
    }
  }
  ASSERT_EQ(Consumers.size(), 3u);
  for (const auto &[Base, Count] : Consumers) {
    (void)Base;
    EXPECT_EQ(Count, 2u);
  }
  EXPECT_EQ(Suppressible, Image.CodePtrRelocSlots);
}

TEST_F(JTE_X86_32, ThreeAdjacentGOTOFFRunsRejectIncompleteOwner) {
  // Every partition must participate in the all-or-nothing proof, including
  // a middle run and a trailing run that used to be conflated as one sibling.
  for (unsigned Run = 0; Run < 3; ++Run) {
    for (unsigned Damage = 0; Damage < 4; ++Damage) {
      SCOPED_TRACE(::testing::Message()
                   << "run=" << Run << " damage=" << Damage);
      auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                           "test_i386_three_switch_loops_o2.o");
      ASSERT_TRUE(static_cast<bool>(ImageOrErr))
          << llvm::toString(ImageOrErr.takeError());
      neverd::BinaryImage &Image = *ImageOrErr;
      ASSERT_EQ(Image.CodePtrRelocSlots.size(), 15u);
      const neverd::va_t Begin = *Image.CodePtrRelocSlots.begin();
      const neverd::va_t Base = Begin + Run * 20u;
      std::set<neverd::va_t> ProtectedSlots;
      if (Damage == 0) {
        size_t Removed = 0;
        for (auto It = Image.DataAddressRelocOperands.begin();
             It != Image.DataAddressRelocOperands.end();) {
          if (It->second.TargetVA == Base) {
            It = Image.DataAddressRelocOperands.erase(It);
            ++Removed;
          } else {
            ++It;
          }
        }
        ASSERT_EQ(Removed, 2u);
      } else if (Damage == 1) {
        bool Damaged = false;
        for (auto &[FieldVA, Field] : Image.DataAddressRelocOperands) {
          (void)FieldVA;
          if (Field.TargetVA == Base) {
            Field.TargetVA = Begin + ((Run + 1) % 3) * 20u;
            Damaged = true;
            break;
          }
        }
        ASSERT_TRUE(Damaged);
      } else if (Damage == 2) {
        ASSERT_EQ(Image.CodePtrRelocSlots.erase(Base + 8u), 1u);
      } else {
        ProtectedSlots.insert(Base + 8u);
      }
      size_t Published = 0;
      const neverd::LowFunc Low = buildI386AdjacentTwoTable(
          Image, 0, &Published, &ProtectedSlots, "i386_three_switch_loops");
      EXPECT_TRUE(Low.JumpTables.empty());
      EXPECT_EQ(Published, 0u);
      EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 6u);
      EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 6u);
      EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
    }
  }
}

TEST_F(JTE_X86_32, ThreeAdjacentGOTOFFRunsRemainOpaqueOnIncompleteProof) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_i386_three_switch_loops_o2.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(
      *ImageOrErr, 1, &Published, nullptr, "i386_three_switch_loops");
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Published, 0u);
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 6u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 6u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_32, AdjacentGOTOFFTablesProveAllFourExactConsumers) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 10u);
  const neverd::va_t FirstBase = *Image.CodePtrRelocSlots.begin();
  const neverd::va_t SecondBase = FirstBase + 5u * 4u;
  ASSERT_EQ(Image.CodePtrRelocSlots.count(SecondBase), 1u);

  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(Image, 0, &Published);
  ASSERT_EQ(Low.JumpTables.size(), 4u);
  EXPECT_EQ(Published, 4u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  EXPECT_EQ(std::count_if(Low.JumpTables.begin(), Low.JumpTables.end(),
                          [&](const neverd::JumpTable &JT) {
                            return JT.BaseAddr == FirstBase;
                          }),
            2);
  EXPECT_EQ(std::count_if(Low.JumpTables.begin(), Low.JumpTables.end(),
                          [&](const neverd::JumpTable &JT) {
                            return JT.BaseAddr == SecondBase;
                          }),
            2);
  std::map<neverd::va_t, std::vector<neverd::va_t>> PhysicalTargets;
  for (neverd::va_t Base : {FirstBase, SecondBase}) {
    auto &Run = PhysicalTargets[Base];
    for (unsigned Slot = 0; Slot < 5; ++Slot) {
      const uint8_t *Bytes = Image.readVA(Base + 4u * Slot, sizeof(uint32_t));
      ASSERT_NE(Bytes, nullptr);
      uint32_t Target = 0;
      std::memcpy(&Target, Bytes, sizeof(Target));
      Run.push_back(Target);
    }
  }
  const std::set<neverd::va_t> FirstTargets(
      PhysicalTargets.at(FirstBase).begin(),
      PhysicalTargets.at(FirstBase).end());
  const std::set<neverd::va_t> SecondTargets(
      PhysicalTargets.at(SecondBase).begin(),
      PhysicalTargets.at(SecondBase).end());
  for (neverd::va_t Target : FirstTargets)
    ASSERT_EQ(SecondTargets.count(Target), 0u);
  for (const neverd::JumpTable &JT : Low.JumpTables) {
    ASSERT_TRUE(JT.HasBaseAddr);
    ASSERT_TRUE(JT.HasDispatchSlotMap);
    ASSERT_EQ(JT.EntrySize, sizeof(uint32_t));
    ASSERT_EQ(JT.SlotIndices.size(), JT.Targets.size());
    ASSERT_FALSE(JT.Targets.empty());
    ASSERT_LE(JT.Targets.size(), 5u);
    const auto Expected = PhysicalTargets.find(JT.BaseAddr);
    ASSERT_NE(Expected, PhysicalTargets.end());
    const auto &OtherTargets =
        JT.BaseAddr == FirstBase ? SecondTargets : FirstTargets;
    for (size_t I = 0; I < JT.Targets.size(); ++I) {
      ASSERT_LT(JT.SlotIndices[I], 5u);
      EXPECT_EQ(JT.Targets[I], Expected->second[JT.SlotIndices[I]]);
      EXPECT_EQ(OtherTargets.count(JT.Targets[I]), 0u);
    }
    for (neverd::va_t Slot : JT.SuppressibleRelocationSlots) {
      EXPECT_GE(Slot, JT.BaseAddr);
      EXPECT_LT(Slot, JT.BaseAddr + 20u);
      EXPECT_EQ((Slot - JT.BaseAddr) % 4u, 0u);
    }
  }
}

TEST_F(JTE_X86_32, AdjacentGOTOFFTablesRejectMissingSecondAnchor) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 10u);
  const neverd::va_t SecondBase = *Image.CodePtrRelocSlots.begin() + 5u * 4u;
  size_t Removed = 0;
  for (auto It = Image.DataAddressRelocOperands.begin();
       It != Image.DataAddressRelocOperands.end();) {
    if (It->second.TargetVA == SecondBase && Removed == 0) {
      It = Image.DataAddressRelocOperands.erase(It);
      ++Removed;
    } else {
      ++It;
    }
  }
  ASSERT_EQ(Removed, 1u);
  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(Image, 0, &Published);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Published, 0u);
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 4u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 4u);
}

TEST_F(JTE_X86_32, AdjacentGOTOFFTablesRejectBothSecondRunAnchors) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 10u);
  const neverd::va_t SecondBase = *Image.CodePtrRelocSlots.begin() + 5u * 4u;
  size_t Removed = 0;
  for (auto It = Image.DataAddressRelocOperands.begin();
       It != Image.DataAddressRelocOperands.end();) {
    if (It->second.TargetVA == SecondBase) {
      It = Image.DataAddressRelocOperands.erase(It);
      ++Removed;
    } else {
      ++It;
    }
  }
  ASSERT_EQ(Removed, 2u);
  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(Image, 0, &Published);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Published, 0u);
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 4u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 4u);
}

TEST_F(JTE_X86_32,
       AdjacentGOTOFFTablesRejectMissingAnchorsWithExtraRawReference) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 10u);
  const neverd::va_t FirstBase = *Image.CodePtrRelocSlots.begin();
  const neverd::va_t SecondBase = FirstBase + 5u * 4u;
  const neverd::Symbol *Function = Image.findSymbol("x86tt_twomachine");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *CodeSection = Image.getSectionFor(Function->Addr);
  ASSERT_NE(CodeSection, nullptr);
  // This separate `mov ecx, imm32` is outside all four indexed LOADs. Make
  // its immediate refer to A and add an otherwise unrelated raw GOTOFF field.
  // The negative identity must count only fields consumed by the four jumps.
  const auto *ExtraReference = Image.findSymbol("x86tt_extra_reference");
  ASSERT_NE(ExtraReference, nullptr);
  const neverd::va_t ExtraField = ExtraReference->Addr + 1u;
  ASSERT_GE(ExtraField, CodeSection->VA);
  ASSERT_LT(ExtraField + 4, CodeSection->VA + CodeSection->Size);
  const uint8_t *Opcode = Image.readVA(ExtraField - 1, 1);
  ASSERT_NE(Opcode, nullptr);
  ASSERT_EQ(*Opcode, 0xb9u);
  const uint32_t BaseValue = static_cast<uint32_t>(FirstBase);
  const uint8_t BaseBytes[4] = {static_cast<uint8_t>(BaseValue),
                                static_cast<uint8_t>(BaseValue >> 8),
                                static_cast<uint8_t>(BaseValue >> 16),
                                static_cast<uint8_t>(BaseValue >> 24)};
  ASSERT_TRUE(Image.writeVA(ExtraField, BaseBytes, sizeof(BaseBytes)));
  const auto Raw =
      std::find_if(Image.Relocations.begin(), Image.Relocations.end(),
                   [&](const neverd::RelocationEntry &Entry) {
                     if (Entry.SectionName != ".rel" + CodeSection->Name ||
                         Entry.Address >= CodeSection->Size)
                       return false;
                     const auto Field = Image.DataAddressRelocOperands.find(
                         CodeSection->VA + Entry.Address);
                     return Field != Image.DataAddressRelocOperands.end() &&
                            Field->second.TargetVA == FirstBase;
                   });
  ASSERT_NE(Raw, Image.Relocations.end());
  neverd::RelocationEntry Extra = *Raw;
  Extra.Address = ExtraField - CodeSection->VA;
  Image.Relocations.push_back(std::move(Extra));
  size_t Removed = 0;
  for (auto It = Image.DataAddressRelocOperands.begin();
       It != Image.DataAddressRelocOperands.end();) {
    if (It->second.TargetVA == SecondBase) {
      It = Image.DataAddressRelocOperands.erase(It);
      ++Removed;
    } else {
      ++It;
    }
  }
  ASSERT_EQ(Removed, 2u);

  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(Image, 0, &Published);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Published, 0u);
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 4u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 4u);
}

TEST_F(JTE_X86_32, AdjacentGOTOFFTablesRejectDamagedDerivedAnchor) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 10u);
  const neverd::va_t FirstBase = *Image.CodePtrRelocSlots.begin();
  const neverd::va_t SecondBase = FirstBase + 5u * 4u;
  bool Damaged = false;
  for (auto &[FieldVA, Field] : Image.DataAddressRelocOperands) {
    (void)FieldVA;
    if (Field.TargetVA == SecondBase) {
      Field.TargetVA = FirstBase;
      Damaged = true;
      break;
    }
  }
  ASSERT_TRUE(Damaged);
  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(Image, 0, &Published);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Published, 0u);
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 4u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 4u);
}

TEST_F(JTE_X86_32, AdjacentGOTOFFTablesRejectSecondRunRelocHole) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 10u);
  const neverd::va_t SecondBase = *Image.CodePtrRelocSlots.begin() + 5u * 4u;
  ASSERT_EQ(Image.CodePtrRelocSlots.erase(SecondBase + 2u * 4u), 1u);
  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(Image, 0, &Published);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Published, 0u);
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 4u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 4u);
}

TEST_F(JTE_X86_32, AdjacentGOTOFFTablesRejectIndependentSecondRunRoot) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 10u);
  const neverd::va_t SecondBase = *Image.CodePtrRelocSlots.begin() + 5u * 4u;
  const std::set<neverd::va_t> ProtectedSlots{SecondBase + 2u * 4u};
  size_t Published = 0;
  const neverd::LowFunc Low =
      buildI386AdjacentTwoTable(Image, 0, &Published, &ProtectedSlots);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Published, 0u);
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 4u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 4u);
}

TEST_F(JTE_X86_32, AdjacentGOTOFFTablesDoNotClaimAnUnrelatedJump) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("x86tt_twomachine");
  ASSERT_NE(Function, nullptr);
  // Keep every GOTOFF relocation, but change the fourth dispatch from
  // `jmp ecx` (the table-loaded target) to `jmp eax` (an unrelated value).
  // A lexical relocation-to-next-branch association would still claim it.
  const auto *Dispatch = Image.findSymbol("x86tt_final_dispatch");
  ASSERT_NE(Dispatch, nullptr);
  const neverd::va_t CallbackBranch = Dispatch->Addr;
  const uint8_t *Original = Image.readVA(CallbackBranch, 2);
  ASSERT_NE(Original, nullptr);
  ASSERT_EQ(Original[0], 0xffu);
  ASSERT_EQ(Original[1], 0xe1u);
  const uint8_t CallbackInsn[2]{0xffu, 0xe0u};
  ASSERT_TRUE(
      Image.writeVA(CallbackBranch, CallbackInsn, sizeof(CallbackInsn)));

  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(Image, 0, &Published);
  EXPECT_EQ(Published, 0u);
  EXPECT_TRUE(std::none_of(Low.JumpTables.begin(), Low.JumpTables.end(),
                           [&](const neverd::JumpTable &JT) {
                             return JT.InsnAddr == CallbackBranch;
                           }));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(CallbackBranch), 0u);
  bool SawIndirectCall = false;
  bool SawIndirectBranch = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Addr == CallbackBranch) {
        SawIndirectCall |= Op.Opcode == neverd::NdOp::INDIR_CALL;
        SawIndirectBranch |= Op.Opcode == neverd::NdOp::INDIR_BR;
      }
  // Nor is it a tail call: the register the function pushed is still on the
  // stack, where a callee would look for its return address.
  EXPECT_FALSE(SawIndirectCall);
  EXPECT_TRUE(SawIndirectBranch);
}

TEST_F(JTE_X86_32, AdjacentGOTOFFFunctionPointerRunsRemainTailCalls) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentFunctionPointerObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("x86tt_fourtails");
  ASSERT_NE(Function, nullptr);
  ASSERT_EQ(Image.CodePtrRelocSlots.size(), 10u);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(
      Builder.jumpTableGroupLifecycleStateForTesting().PublishedMemberCount,
      0u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  std::set<neverd::va_t> TailCalls;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Opcode == neverd::NdOp::INDIR_CALL)
        TailCalls.insert(Op.Addr);
  EXPECT_EQ(TailCalls.size(), 4u);
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 0u);
}

TEST_F(JTE_X86_32, AdjacentGOTOFFTablesEvidenceExhaustionFailsClosed) {
  auto ImageOrErr = neverd::loadBinary(i386AdjacentTwoTableObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  size_t Published = 0;
  const neverd::LowFunc Low = buildI386AdjacentTwoTable(Image, 1, &Published);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_EQ(Published, 0u);
  EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
  EXPECT_EQ(countI386AdjacentTwoTableIndirectBranches(Low), 4u);
}

// A loop writes through ESP between calls, so the spilled GOT register is only
// safe from those writes if each call returned with ESP where it was. In an ELF
// object the callee's own body can say so; nothing else about the call can.
TEST_F(JTE_X86_32, CalleeBodyAnswersForEspAcrossACallInALoop) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Clang unavailable";
  struct Case {
    const char *Name;
    const char *Helper;
    bool Recovered;
  };
  const Case Cases[] = {
      {"pops nothing",
       "pushl %ebp\n movl %esp, %ebp\n movl 8(%ebp), %eax\n"
       " andl $3, %eax\n popl %ebp\n retl\n",
       true},
      {"its callee pops nothing",
       "calll leaf\n retl\nleaf:\n xorl %eax, %eax\n retl\n", true},
      {"pops its argument", "xorl %eax, %eax\n retl $4\n", false},
      {"returns from elsewhere on the stack",
       "xorl %eax, %eax\n addl $4, %esp\n retl\n", false},
      {"its callee is undefined",
       "subl $12, %esp\n calll elsewhere@PLT\n addl $12, %esp\n retl\n", false},
  };
  for (const Case &C : Cases) {
    SCOPED_TRACE(C.Name);
    const fs::path Source = tmpFile("callee_stack.s");
    const fs::path Object = tmpFile("callee_stack.o");
    {
      std::ofstream File(Source);
      File << R"(.text
.globl loop_dispatch
.type loop_dispatch,@function
loop_dispatch:
  pushl %ebp
  movl %esp, %ebp
  pushl %ebx
  subl $0x24, %esp
  calll .Lpc
.Lpc:
  popl %eax
.Lgot:
  addl $_GLOBAL_OFFSET_TABLE_+(.Lgot-.Lpc), %eax
  movl %eax, -0x1c(%ebp)
  movl $0, -0x10(%ebp)
.Lloop:
  cmpl $120, -0x10(%ebp)
  jge .Ldone
  movl -0x1c(%ebp), %ebx
  movl 8(%ebp), %ecx
  movl %esp, %eax
  movl %ecx, (%eax)
  calll helper
  movl %eax, -0x20(%ebp)
  subl $3, %eax
  ja .Lnext
  movl -0x1c(%ebp), %eax
  movl -0x20(%ebp), %ecx
  movl .Ltable@GOTOFF(%eax,%ecx,4), %ecx
  addl %ecx, %eax
  jmpl *%eax
.Lcase0:
  movl $1, -0x18(%ebp)
  jmp .Lnext
.Lcase1:
  movl $3, -0x18(%ebp)
  jmp .Lnext
.Lcase2:
  movl $5, -0x18(%ebp)
  jmp .Lnext
.Lcase3:
  movl $7, -0x18(%ebp)
.Lnext:
  incl -0x10(%ebp)
  jmp .Lloop
.Ldone:
  movl -0x18(%ebp), %eax
  addl $0x24, %esp
  popl %ebx
  popl %ebp
  retl
.size loop_dispatch, .-loop_dispatch
.type helper,@function
helper:
)" << C.Helper
           << R"(.size helper, .-helper
.section .rodata
.p2align 2
.Ltable:
  .long .Lcase0@GOTOFF
  .long .Lcase1@GOTOFF
  .long .Lcase2@GOTOFF
  .long .Lcase3@GOTOFF
)";
    }
    auto Compiled =
        exec(NEVERD_TEST_CLANG, {"-target", "i386-linux-gnu", "-c",
                                 Source.string(), "-o", Object.string()});
    ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
    auto ImageOrErr = neverd::loadBinary(Object);
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    const auto &Image = *ImageOrErr;
    const auto *Function = Image.findSymbol("loop_dispatch");
    ASSERT_NE(Function, nullptr);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_EQ(Low.JumpTables.size() == 1 &&
                  Low.JumpTables.front().Targets.size() == 4,
              C.Recovered);
  }
}

TEST_F(JTE_X86_32, StackMemcpyTableNeedsDedicatedEvidenceCeiling) {
  auto ImageOrErr = neverd::loadBinary(i386StackPICObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_stack_loc8_budget");
  ASSERT_NE(Function, nullptr);

  auto BuildWithBudget = [&](size_t Budget) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    Builder.setStackTableEvidenceBudgetForTesting(Budget);
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };
  auto Recovered = [](const neverd::LowFunc &Low) {
    return Low.JumpTables.size() == 1 &&
           Low.JumpTables.front().Targets.size() == 8;
  };

  // The table's initializer lies in the object's .data.rel.ro, which the
  // loader maps read-only once relocated, as a linker's RELRO does. The
  // budget proof starts only with that protection.
  ASSERT_GE(Image.CodePtrRelocSlots.size(), 8u);
  auto Initializer = std::find_if(
      Image.Segments.begin(), Image.Segments.end(), [&](const auto &S) {
        return S.contains(*Image.CodePtrRelocSlots.begin());
      });
  ASSERT_NE(Initializer, Image.Segments.end());
  ASSERT_TRUE(Initializer->isWritable());
  ASSERT_TRUE(Initializer->ReadOnlyAfterRelocations);
  Initializer->ReadOnlyAfterRelocations = false;
  EXPECT_FALSE(Recovered(
      BuildWithBudget(neverd::limits::kMaxJumpTableStackEvidenceWork)));
  Initializer->ReadOnlyAfterRelocations = true;

  const neverd::LowFunc Full =
      BuildWithBudget(neverd::limits::kMaxJumpTableStackEvidenceWork);
  ASSERT_TRUE(Recovered(Full));
  const neverd::va_t Branch = Full.JumpTables.front().InsnAddr;

  size_t Lo = 1;
  size_t Hi = neverd::limits::kMaxJumpTableStackEvidenceWork;
  while (Lo < Hi) {
    const size_t Mid = Lo + (Hi - Lo) / 2;
    if (Recovered(BuildWithBudget(Mid)))
      Hi = Mid;
    else
      Lo = Mid + 1;
  }
  const size_t MinimumSuccessfulBudget = Lo;
  EXPECT_GT(MinimumSuccessfulBudget, neverd::limits::kMaxJumpTableEvidenceWork);
  EXPECT_TRUE(Recovered(BuildWithBudget(MinimumSuccessfulBudget)));

  const neverd::LowFunc Exhausted =
      BuildWithBudget(MinimumSuccessfulBudget - 1);
  EXPECT_TRUE(Exhausted.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Exhausted.UnsafeIndirectBranchAddresses.count(Branch));
}

TEST_F(JTE_X86_32, GOTPCModelRequiresLifterAuthenticatedCallPopSeed) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotpc_call_pop_seed");
  ASSERT_NE(Function, nullptr);
  size_t FunctionGOTPCFields = 0;
  for (const auto &[FieldVA, Field] : Image.I386GOTPCFields) {
    (void)Field;
    if (FieldVA >= Function->Addr && FieldVA < Function->Addr + Function->Size)
      ++FunctionGOTPCFields;
  }
  ASSERT_EQ(FunctionGOTPCFields, 1u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr,
                                            "jt_i386_gotpc_call_pop_seed");

  ASSERT_EQ(Low.I386GetPcOccurrences.size(), 1u);
  ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  const auto &GetPc = Low.I386GetPcOccurrences.front();
  const auto &Model = Low.RelocatedInstructionScalarModelOccurrences.front();
  EXPECT_EQ(GetPc.PCValue, 5u);
  EXPECT_EQ(GetPc.CallInstructionAddr, 0u);
  EXPECT_EQ(GetPc.InstructionAddr, 5u);
  EXPECT_EQ(GetPc.OutputOpcode, neverd::NdOp::COPY);
  const neverd::LowOp *SeedCopy = findExactLowOp(
      Low, GetPc.InstructionAddr, GetPc.OpSeq, GetPc.OutputOpcode);
  ASSERT_NE(SeedCopy, nullptr);
  ASSERT_EQ(SeedCopy->NumInputs, 1u);
  EXPECT_EQ(GetPc.InputWitness, SeedCopy->Inputs[0]);
  EXPECT_FALSE(GetPc.RawPCAuthenticated)
      << "ELF must publish only the paired GOTPC scalar model";
  EXPECT_TRUE(SeedCopy->Inputs[0].isTemp())
      << "the occurrence must name the real pop LOAD/COPY, not a synthetic "
         "constant overwrite";
  const neverd::LowOp *SeedLoad = nullptr;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Addr == GetPc.InstructionAddr && Op.Opcode == neverd::NdOp::LOAD &&
          Op.Output == SeedCopy->Inputs[0]) {
        ASSERT_EQ(SeedLoad, nullptr);
        SeedLoad = &Op;
      }
  ASSERT_NE(SeedLoad, nullptr);
  ASSERT_EQ(SeedLoad->NumInputs, 1u);
  EXPECT_TRUE(SeedLoad->Inputs[0].isReg());
  const neverd::LowOp *StackAdvance = nullptr;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Addr == GetPc.InstructionAddr &&
          Op.Opcode == neverd::NdOp::INT_ADD && Op.NumInputs == 2 &&
          Op.Output.isTemp() && Op.Output.Size == 4 &&
          Op.Inputs[0] == SeedLoad->Inputs[0] && Op.Inputs[1].isConst() &&
          Op.Inputs[1].Size == 4 && Op.Inputs[1].Offset == 4) {
        ASSERT_EQ(StackAdvance, nullptr);
        StackAdvance = &Op;
      }
  ASSERT_NE(StackAdvance, nullptr)
      << "POP must stage its architectural stack update before writing the "
         "destination";
  const neverd::LowOp *StackCommit = nullptr;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Addr == GetPc.InstructionAddr && Op.Opcode == neverd::NdOp::COPY &&
          Op.NumInputs == 1 && Op.Output == SeedLoad->Inputs[0] &&
          Op.Inputs[0] == StackAdvance->Output) {
        ASSERT_EQ(StackCommit, nullptr);
        StackCommit = &Op;
      }
  ASSERT_NE(StackCommit, nullptr);
  EXPECT_LT(SeedLoad->Seq, StackAdvance->Seq);
  EXPECT_LT(StackAdvance->Seq, StackCommit->Seq);
  EXPECT_LT(StackCommit->Seq, SeedCopy->Seq)
      << "the POP destination write must remain last for POP ESP correctness";
  EXPECT_EQ(Model.Model, neverd::RelocatedInstructionScalarModelOccurrence::
                             ModelKind::I386ELFGOTBaseZero);
  EXPECT_EQ(Model.SeedInstructionAddr, GetPc.InstructionAddr);
  EXPECT_EQ(Model.SeedOpSeq, GetPc.OpSeq);
  EXPECT_EQ(Model.SeedOpcode, GetPc.OutputOpcode);
  EXPECT_EQ(Model.SeedOutputWitness, GetPc.OutputWitness);
}

TEST_F(JTE_X86_32, GOTPCModelRejectsRelocationFreeAbsoluteAddressSeed) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotpc_absolute_seed");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr,
                                            "jt_i386_gotpc_absolute_seed");

  EXPECT_TRUE(Low.I386GetPcOccurrences.empty());
  EXPECT_TRUE(Low.RelocatedInstructionScalarModelOccurrences.empty())
      << "a role-neutral Address constant with the expected numeric value "
         "must not authenticate the relocatable GOTPC model";
}

TEST_F(JTE_X86_32, GOTPCModelRejectsAddressTakenPopEntry) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("jt_i386_gotpc_rooted_pop");
  const neverd::Symbol *Pointer =
      Image.findSymbol("jt_i386_gotpc_rooted_pop_pointer");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Pointer, nullptr);
  ASSERT_TRUE(Image.CodePtrRelocSlots.count(Pointer->Addr));

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, "jt_i386_gotpc_rooted_pop");

  ASSERT_EQ(Low.I386GetPcOccurrences.size(), 1u);
  const auto &GetPc = Low.I386GetPcOccurrences.front();
  const neverd::LowOp *SeedCopy = findExactLowOp(
      Low, GetPc.InstructionAddr, GetPc.OpSeq, GetPc.OutputOpcode);
  ASSERT_NE(SeedCopy, nullptr);
  ASSERT_EQ(SeedCopy->NumInputs, 1u);
  EXPECT_EQ(GetPc.InputWitness, SeedCopy->Inputs[0]);
  EXPECT_FALSE(GetPc.RawPCAuthenticated);
  EXPECT_TRUE(SeedCopy->Inputs[0].isTemp())
      << "an independently reachable pop must retain its actual stack value";
  EXPECT_TRUE(Low.RelocatedInstructionScalarModelOccurrences.empty())
      << "an address-taken pop has an independent live-in and cannot inherit "
         "the adjacent call's pushed PC";
}

TEST_F(JTE_X86_32, GOTOFFSwitchRequiresExactCallPopAndDataFieldOccurrences) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Positive =
      Image.findSymbol("jt_i386_gotoff_switch_call_pop");
  const neverd::Symbol *Negative =
      Image.findSymbol("jt_i386_gotoff_switch_absolute_seed");
  const neverd::Symbol *Table = Image.findSymbol("jt_i386_gotoff_switch_table");
  ASSERT_NE(Positive, nullptr);
  ASSERT_NE(Negative, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 4u);

  auto Recover = [&](const neverd::Symbol &Function) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::X86));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function.Addr, Function.Name);
  };

  const neverd::LowFunc Authenticated = Recover(*Positive);
  ASSERT_EQ(Authenticated.JumpTables.size(), 1u);
  EXPECT_EQ(Authenticated.JumpTables.front().Targets.size(), 5u);

  const neverd::LowFunc Unauthenticated = Recover(*Negative);
  EXPECT_TRUE(Unauthenticated.JumpTables.empty())
      << "a numerically equal absolute seed is not an exact GOTPC producer";
  // The jump still reads labels of its own function through the exact
  // field.  A call through the table could reach none of them, so it stays a
  // branch no proof gives a target, and goes to the label its value names.
  EXPECT_FALSE(lowFunctionHasOpcode(Unauthenticated, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(Unauthenticated, neverd::NdOp::INDIR_BR));
  EXPECT_EQ(Unauthenticated.UnsafeIndirectBranchAddresses.size(), 1u);
  ASSERT_EQ(Unauthenticated.ValueDispatches.size(), 1u);
  EXPECT_FALSE(Unauthenticated.ValueDispatches.front().Targets.empty());

  std::vector<neverd::va_t> MatchingFields;
  for (const auto &[FieldVA, Field] : Image.DataAddressRelocOperands)
    if (FieldVA >= Positive->Addr &&
        FieldVA < Positive->Addr + Positive->Size &&
        Field.Width == Image.getPointerSize() && Field.TargetVA == Table->Addr)
      MatchingFields.push_back(FieldVA);
  ASSERT_EQ(MatchingFields.size(), 1u);
  const neverd::va_t FieldVA = MatchingFields.front();
  const neverd::RelocatedAddressField SavedField =
      Image.DataAddressRelocOperands.at(FieldVA);

  Image.DataAddressRelocOperands.erase(FieldVA);
  EXPECT_TRUE(Recover(*Positive).JumpTables.empty())
      << "the numeric GOTOFF displacement cannot replace its exact field";

  Image.DataAddressRelocOperands.emplace(FieldVA, SavedField);
  Image.DataAddressRelocOperands.at(FieldVA).TargetOwnerVA = neverd::InvalidVA;
  EXPECT_TRUE(Recover(*Positive).JumpTables.empty())
      << "a GOTOFF field without an authenticated target owner must fail "
         "closed";

  Image.DataAddressRelocOperands.at(FieldVA) = SavedField;
  ASSERT_EQ(SavedField.Kind, neverd::RelocatedAddressFieldKind::I386ELFGOTOFF);
  Image.DataAddressRelocOperands.at(FieldVA).Kind =
      neverd::RelocatedAddressFieldKind::Generic;
  EXPECT_TRUE(Recover(*Positive).JumpTables.empty())
      << "an absolute relocation with the same folded value and owner must "
         "not borrow GOTOFF semantics";
}

TEST_F(JTE_X86_32, GOTOFFPeeledLoopKeepsPerDispatchDomains) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_peeled_loop");
  const auto *First = Image.findSymbol("jt_i386_gotoff_peeled_first_branch");
  const auto *Loop = Image.findSymbol("jt_i386_gotoff_peeled_loop_branch");
  const auto *Storage = Image.findSymbol("jt_i386_gotoff_peeled_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Loop, nullptr);
  ASSERT_NE(Storage, nullptr);
  ASSERT_EQ(Storage->Size, 32u);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 2u);
  std::set<neverd::va_t> Dispatches;
  for (const auto &Table : Low.JumpTables) {
    EXPECT_TRUE(Dispatches.insert(Table.InsnAddr).second);
    EXPECT_EQ(Table.BaseAddr, Storage->Addr);
    EXPECT_TRUE(Table.HasDispatchSlotMap);
    ASSERT_EQ(Table.Targets.size(), Table.SlotIndices.size());
    for (size_t I = 0; I < Table.Targets.size(); ++I) {
      ASSERT_LT(Table.SlotIndices[I], 8u);
      const uint8_t *Bytes =
          Image.readVA(Storage->Addr + 4 * Table.SlotIndices[I], 4);
      ASSERT_NE(Bytes, nullptr);
      const uint32_t Target = uint32_t{Bytes[0]} | uint32_t{Bytes[1]} << 8 |
                              uint32_t{Bytes[2]} << 16 |
                              uint32_t{Bytes[3]} << 24;
      EXPECT_EQ(Table.Targets[I], Target);
    }
    if (Table.InsnAddr == First->Addr) {
      EXPECT_EQ(Table.Targets.size(), 4u);
      EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{1, 3, 5, 7}));
      EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{1, 3, 5, 7}));
    } else {
      EXPECT_EQ(Table.InsnAddr, Loop->Addr);
      EXPECT_EQ(Table.Targets.size(), 8u);
      EXPECT_EQ(Table.CaseLabels,
                (std::vector<int64_t>{0, 1, 2, 3, 4, 5, 6, 7}));
      EXPECT_EQ(Table.SlotIndices,
                (std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6, 7}));
    }
  }
  EXPECT_EQ(Dispatches, (std::set<neverd::va_t>{First->Addr, Loop->Addr}));
  EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_32, GOTOFFJointLoopProvesBothFiniteDispatches) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_joint_loop");
  const auto *First = Image.findSymbol("jt_i386_gotoff_joint_first_branch");
  const auto *Second = Image.findSymbol("jt_i386_gotoff_joint_second_branch");
  const auto *Storage = Image.findSymbol("jt_i386_gotoff_joint_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);
  ASSERT_NE(Storage, nullptr);
  ASSERT_EQ(Storage->Size, 20u);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 2u);
  for (const auto &Table : Low.JumpTables) {
    EXPECT_EQ(Table.BaseAddr, Storage->Addr);
    ASSERT_TRUE(Table.HasDispatchSlotMap);
    if (Table.InsnAddr == First->Addr) {
      EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 1}));
      EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{0, 1}));
    } else {
      EXPECT_EQ(Table.InsnAddr, Second->Addr);
      EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{2, 3, 4}));
      EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{2, 3, 4}));
    }
  }
  EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
}

TEST_F(JTE_X86_32, GOTOFFJointLoopRejectsInvalidSiblingEvidence) {
  for (unsigned Variant = 0; Variant != 3; ++Variant) {
    SCOPED_TRACE(Variant);
    auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    auto &Image = *ImageOrErr;
    const auto *Function = Image.findSymbol("jt_i386_gotoff_joint_loop");
    const auto *Second = Image.findSymbol("jt_i386_gotoff_joint_second_branch");
    const auto *Storage = Image.findSymbol("jt_i386_gotoff_joint_table");
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Second, nullptr);
    ASSERT_NE(Storage, nullptr);
    size_t Mutations = 0;
    if (Variant == 0) {
      // Numeric equality with the same object is insufficient without the
      // second instruction's exact GOTOFF relocation role.
      for (auto &[FieldVA, Field] : Image.DataAddressRelocOperands)
        if (FieldVA >= Function->Addr &&
            FieldVA < Function->Addr + Function->Size &&
            Field.TargetVA == Storage->Addr && FieldVA > Second->Addr - 16 &&
            FieldVA < Second->Addr) {
          Field.Kind = neverd::RelocatedAddressFieldKind::Generic;
          ++Mutations;
        }
    } else if (Variant == 1) {
      for (auto It = Image.I386GOTPCFields.begin();
           It != Image.I386GOTPCFields.end();) {
        if (It->first >= Function->Addr &&
            It->first < Function->Addr + Function->Size) {
          It = Image.I386GOTPCFields.erase(It);
          ++Mutations;
        } else {
          ++It;
        }
      }
    } else {
      for (auto &Symbol : Image.Symbols)
        if (Symbol.Name == "jt_i386_gotoff_joint_table") {
          Symbol.Size += 4;
          ++Mutations;
        }
    }
    ASSERT_EQ(Mutations, 1u);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_TRUE(std::none_of(
        Low.JumpTables.begin(), Low.JumpTables.end(),
        [&](const auto &Table) { return Table.InsnAddr == Second->Addr; }));
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
  }
}

TEST_F(JTE_X86_32, GOTOFFJointLoopRejectsOutOfRangeAndExhaustion) {
  auto Run = [&](const char *FunctionName, const char *SecondName,
                 std::optional<size_t> Budget) {
    auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
    EXPECT_TRUE(static_cast<bool>(ImageOrErr));
    if (!ImageOrErr)
      return;
    const auto &Image = *ImageOrErr;
    const auto *Function = Image.findSymbol(FunctionName);
    const auto *Second = Image.findSymbol(SecondName);
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Second, nullptr);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    if (Budget)
      Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_TRUE(std::none_of(
        Low.JumpTables.begin(), Low.JumpTables.end(),
        [&](const auto &Table) { return Table.InsnAddr == Second->Addr; }));
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
  };
  Run("jt_i386_gotoff_joint_oob_loop", "jt_i386_gotoff_joint_oob_second_branch",
      std::nullopt);
  Run("jt_i386_gotoff_joint_loop", "jt_i386_gotoff_joint_second_branch",
      size_t{0});
}

TEST_F(JTE_X86_32, GOTOFFJointSingletonProvesExactDomains) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function =
      Image.findSymbol("jt_i386_gotoff_joint_singleton_loop");
  const auto *First =
      Image.findSymbol("jt_i386_gotoff_joint_singleton_first_branch");
  const auto *Second =
      Image.findSymbol("jt_i386_gotoff_joint_singleton_second_branch");
  const auto *Storage =
      Image.findSymbol("jt_i386_gotoff_joint_singleton_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);
  ASSERT_NE(Storage, nullptr);
  ASSERT_EQ(Storage->Size, 20u);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 2u);
  std::set<neverd::va_t> Seen;
  for (const auto &Table : Low.JumpTables) {
    Seen.insert(Table.InsnAddr);
    EXPECT_EQ(Table.BaseAddr, Storage->Addr);
    EXPECT_TRUE(Table.HasDispatchSlotMap);
    if (Table.InsnAddr == First->Addr) {
      EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0}));
      EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{0}));
    } else if (Table.InsnAddr == Second->Addr) {
      EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 1, 2, 3, 4}));
      EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{0, 1, 2, 3, 4}));
    } else {
      ADD_FAILURE() << "unexpected branch";
    }
  }
  EXPECT_EQ(Seen, (std::set<neverd::va_t>{First->Addr, Second->Addr}));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
}

TEST_F(JTE_X86_32, GOTOFFJointSingletonPoisonRetiresBothDispatches) {
  for (unsigned Variant = 0; Variant < 4; ++Variant) {
    SCOPED_TRACE(Variant);
    auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    auto &Image = *ImageOrErr;
    const auto *Function =
        Image.findSymbol("jt_i386_gotoff_joint_singleton_loop");
    const auto *First =
        Image.findSymbol("jt_i386_gotoff_joint_singleton_first_branch");
    const auto *Second =
        Image.findSymbol("jt_i386_gotoff_joint_singleton_second_branch");
    const auto *Storage =
        Image.findSymbol("jt_i386_gotoff_joint_singleton_table");
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(First, nullptr);
    ASSERT_NE(Second, nullptr);
    ASSERT_NE(Storage, nullptr);
    size_t Mutations = 0;
    if (Variant == 0) {
      for (auto &[FieldVA, Field] : Image.DataAddressRelocOperands)
        if (FieldVA > Second->Addr - 16 && FieldVA < Second->Addr &&
            Field.TargetVA == Storage->Addr &&
            Field.Kind == neverd::RelocatedAddressFieldKind::I386ELFGOTOFF) {
          Field.Kind = neverd::RelocatedAddressFieldKind::Generic;
          ++Mutations;
        }
    } else if (Variant == 1) {
      for (auto It = Image.I386GOTPCFields.begin();
           It != Image.I386GOTPCFields.end();) {
        if (It->first >= Function->Addr &&
            It->first < Function->Addr + Function->Size) {
          It = Image.I386GOTPCFields.erase(It);
          ++Mutations;
        } else
          ++It;
      }
    } else if (Variant == 2) {
      for (auto &Symbol : Image.Symbols)
        if (Symbol.Name == "jt_i386_gotoff_joint_singleton_table") {
          Symbol.Size += 4;
          ++Mutations;
        }
    } else {
      Mutations = Image.CodePtrRelocSlots.erase(Storage->Addr + 4 * 4);
    }
    ASSERT_EQ(Mutations, 1u);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
    EXPECT_FALSE(Builder.hasMaskFixedPointExplorationTargetsForTesting());
  }
}

TEST_F(JTE_X86_32, GOTOFFJointSingletonBudgetsRetireBothDispatches) {
  for (unsigned Variant = 0; Variant < 4; ++Variant) {
    SCOPED_TRACE(Variant);
    auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    const auto &Image = *ImageOrErr;
    const auto *Function =
        Image.findSymbol("jt_i386_gotoff_joint_singleton_loop");
    ASSERT_NE(Function, nullptr);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    if (Variant == 0)
      Builder.setMaskFixedPointEvidenceBudgetForTesting(0);
    if (Variant == 1)
      Builder.setFiniteSetSymbolEvidenceBudgetForTesting(0);
    if (Variant == 2)
      Builder.setI386GOTModelEvidenceBudgetForTesting(0);
    if (Variant == 3)
      Builder.setI386GOTOFFProposalEvidenceBudgetForTesting(0);
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
    EXPECT_FALSE(Builder.hasMaskFixedPointExplorationTargetsForTesting());
  }
}

TEST_F(JTE_X86_32, GOTOFFPeeledDecKeepsOddKnownOneDomain) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFForcepeelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_peeled_dec");
  const auto *Branch = Image.findSymbol("jt_i386_gotoff_peeled_dec_branch");
  const auto *Storage = Image.findSymbol("jt_i386_gotoff_peeled_dec_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Branch, nullptr);
  ASSERT_NE(Storage, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const auto &Table = Low.JumpTables.front();
  EXPECT_EQ(Table.InsnAddr, Branch->Addr);
  EXPECT_EQ(Table.BaseAddr, Storage->Addr);
  EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 2, 4, 6}));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_32, GOTOFFPeeledDecTwoKeepsDistinctTableDomains) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFForcepeelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_peeled_dec_two");
  const auto *First =
      Image.findSymbol("jt_i386_gotoff_peeled_dec_two_first_branch");
  const auto *Loop =
      Image.findSymbol("jt_i386_gotoff_peeled_dec_two_loop_branch");
  const auto *FirstTab =
      Image.findSymbol("jt_i386_gotoff_peeled_dec_two_first");
  const auto *SecondTab =
      Image.findSymbol("jt_i386_gotoff_peeled_dec_two_second");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Loop, nullptr);
  ASSERT_NE(FirstTab, nullptr);
  ASSERT_NE(SecondTab, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  std::string Dump;
  llvm::raw_string_ostream OS(Dump);
  OS << "tables=" << Low.JumpTables.size()
     << " graph=" << Builder.i386GOTOFFGraphQueryIssuedForTesting()
     << " firstTab=" << llvm::utohexstr(FirstTab->Addr)
     << " sz=" << FirstTab->Size
     << " secondTab=" << llvm::utohexstr(SecondTab->Addr)
     << " sz=" << SecondTab->Size << "\nGOTOFF:";
  for (const auto &[VA, Field] : Image.DataAddressRelocOperands)
    if (VA >= Function->Addr && VA < Function->Addr + Function->Size)
      OS << " f=" << llvm::utohexstr(VA)
         << " t=" << llvm::utohexstr(Field.TargetVA)
         << " o=" << llvm::utohexstr(Field.TargetOwnerVA) << ";";
  OS << "\n";
  ASSERT_EQ(Low.JumpTables.size(), 2u) << Dump;
  for (const auto &Table : Low.JumpTables) {
    if (Table.InsnAddr == First->Addr) {
      EXPECT_EQ(Table.BaseAddr, FirstTab->Addr);
      EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 2, 4, 6}));
    } else {
      EXPECT_EQ(Table.InsnAddr, Loop->Addr);
      EXPECT_EQ(Table.BaseAddr, SecondTab->Addr);
      EXPECT_EQ(Table.SlotIndices,
                (std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6, 7}));
    }
  }
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_32, AnonAdjacentGOTOFFPeeledDecKeepsPerDispatchDomains) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFForcepeelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_forcepeel_anon");
  const auto *First =
      Image.findSymbol("jt_i386_gotoff_forcepeel_anon_first_branch");
  const auto *Loop =
      Image.findSymbol("jt_i386_gotoff_forcepeel_anon_loop_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Loop, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  std::string Dump;
  llvm::raw_string_ostream OS(Dump);
  OS << "tables=" << Low.JumpTables.size()
     << " models=" << Low.RelocatedInstructionScalarModelOccurrences.size()
     << " graph=" << Builder.i386GOTOFFGraphQueryIssuedForTesting()
     << " budget-exh="
     << Builder.i386GOTOFFGraphQueryBudgetExhaustedForTesting() << " group="
     << Builder.jumpTableGroupLifecycleStateForTesting().LastProof.Stage
     << " indir-call=" << lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL)
     << "\n";
  OS << "CodePtr:";
  for (auto VA : Image.CodePtrRelocSlots)
    OS << " " << llvm::utohexstr(VA);
  OS << "\nAnchors:";
  for (auto VA : Image.RelCodeTableAnchors)
    OS << " " << llvm::utohexstr(VA);
  OS << "\nGOTOFF:";
  for (const auto &[VA, Field] : Image.DataAddressRelocOperands)
    if (VA >= Function->Addr && VA < Function->Addr + Function->Size)
      OS << " f=" << llvm::utohexstr(VA)
         << " t=" << llvm::utohexstr(Field.TargetVA)
         << " o=" << llvm::utohexstr(Field.TargetOwnerVA) << ";";
  OS << "\n";
  for (const auto &Table : Low.JumpTables)
    OS << "  JT insn=" << llvm::utohexstr(Table.InsnAddr)
       << " base=" << llvm::utohexstr(Table.BaseAddr)
       << " n=" << Table.Targets.size() << " slots=" << Table.SlotIndices.size()
       << "\n";

  ASSERT_EQ(Low.JumpTables.size(), 2u) << Dump;
  std::set<neverd::va_t> Dispatches;
  std::set<neverd::va_t> Bases;
  for (const auto &Table : Low.JumpTables) {
    EXPECT_TRUE(Dispatches.insert(Table.InsnAddr).second);
    Bases.insert(Table.BaseAddr);
    EXPECT_TRUE(Table.HasDispatchSlotMap);
    ASSERT_EQ(Table.Targets.size(), Table.SlotIndices.size());
    for (size_t I = 0; I < Table.Targets.size(); ++I) {
      const uint8_t *Bytes =
          Image.readVA(Table.BaseAddr + 4 * Table.SlotIndices[I], 4);
      ASSERT_NE(Bytes, nullptr);
      const uint32_t Target = uint32_t{Bytes[0]} | uint32_t{Bytes[1]} << 8 |
                              uint32_t{Bytes[2]} << 16 |
                              uint32_t{Bytes[3]} << 24;
      EXPECT_EQ(Table.Targets[I], Target);
    }
    if (Table.InsnAddr == First->Addr) {
      EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 2, 4, 6}));
    } else {
      EXPECT_EQ(Table.InsnAddr, Loop->Addr);
      EXPECT_EQ(Table.SlotIndices,
                (std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6, 7}));
    }
  }
  EXPECT_EQ(Dispatches, (std::set<neverd::va_t>{First->Addr, Loop->Addr}));
  EXPECT_EQ(Bases.size(), 2u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL)) << Dump;
}

TEST_F(JTE_X86_32, GOTOFFStackLoopKeepsDistinctTableDomains) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFStackGroupObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_two_stack_tables");
  const auto *First = Image.findSymbol("jt_i386_gotoff_two_stack_first_table");
  const auto *Second =
      Image.findSymbol("jt_i386_gotoff_two_stack_second_table");
  const auto *FirstBranch =
      Image.findSymbol("jt_i386_gotoff_two_stack_first_branch");
  const auto *SecondBranch =
      Image.findSymbol("jt_i386_gotoff_two_stack_second_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);
  ASSERT_NE(FirstBranch, nullptr);
  ASSERT_NE(SecondBranch, nullptr);
  ASSERT_EQ(Second->Addr, First->Addr + 28);
  for (unsigned Slot = 0; Slot != 14; ++Slot)
    ASSERT_TRUE(Image.CodePtrRelocSlots.count(First->Addr + 4 * Slot));

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  EXPECT_TRUE(Builder.i386GOTOFFGraphQueryIssuedForTesting());
  EXPECT_FALSE(Builder.i386GOTOFFGraphQueryBudgetExhaustedForTesting());
  ASSERT_EQ(Low.JumpTables.size(), 2u);
  std::set<neverd::va_t> Bases;
  for (const auto &Table : Low.JumpTables) {
    EXPECT_TRUE(Bases.insert(Table.BaseAddr).second);
    if (Table.InsnAddr == FirstBranch->Addr)
      EXPECT_EQ(Table.BaseAddr, First->Addr);
    else {
      EXPECT_EQ(Table.InsnAddr, SecondBranch->Addr);
      EXPECT_EQ(Table.BaseAddr, Second->Addr);
    }
    EXPECT_TRUE(Table.HasDispatchSlotMap);
    EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6}));
    // LowIR represents dense identity labels implicitly with an empty vector.
    // Explicit labels must describe the same domain for each separate table.
    if (!Table.CaseLabels.empty())
      EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{0, 1, 2, 3, 4, 5, 6}));
    ASSERT_EQ(Table.Targets.size(), 7u);
    for (unsigned Slot = 0; Slot != 7; ++Slot) {
      const uint8_t *Bytes = Image.readVA(Table.BaseAddr + 4 * Slot, 4);
      ASSERT_NE(Bytes, nullptr);
      const uint32_t Target = uint32_t{Bytes[0]} | uint32_t{Bytes[1]} << 8 |
                              uint32_t{Bytes[2]} << 16 |
                              uint32_t{Bytes[3]} << 24;
      EXPECT_EQ(Table.Targets[Slot], Target);
    }
  }
  EXPECT_EQ(Bases, (std::set<neverd::va_t>{First->Addr, Second->Addr}));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_32, GOTOFFStackLoopRejectsUninitializedModelAndStaleGuard) {
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    SCOPED_TRACE(Variant);
    const bool StaleGuard = Variant != 0;
    auto ImageOrErr = neverd::loadBinary(i386GOTOFFStackGroupObj());
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    auto &Image = *ImageOrErr;
    const auto *Function = Image.findSymbol("jt_i386_gotoff_two_stack_tables");
    const auto *Branch = Image.findSymbol(
        Variant == 2 ? "jt_i386_gotoff_two_stack_second_branch"
                     : "jt_i386_gotoff_two_stack_first_branch");
    const std::array<const char *, 4> MutationNames{
        "jt_i386_gotoff_two_stack_got_store",
        "jt_i386_gotoff_two_stack_first_guard",
        "jt_i386_gotoff_two_stack_second_guard",
        "jt_i386_gotoff_two_stack_first_guard"};
    const auto *Mutation = Image.findSymbol(MutationNames[Variant]);
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Branch, nullptr);
    ASSERT_NE(Mutation, nullptr);
    const std::array<uint8_t, 3> Expected =
        StaleGuard ? std::array<uint8_t, 3>{0x83, 0xf8, 0x06}
                   : std::array<uint8_t, 3>{0x89, 0x45, 0xfc};
    const uint8_t *Bytes = Image.readVA(Mutation->Addr, Expected.size());
    ASSERT_NE(Bytes, nullptr);
    ASSERT_TRUE(std::equal(Expected.begin(), Expected.end(), Bytes));
    // SUB sets the same unsigned guard flags as CMP, but changes the LOAD's
    // index from k to k-6. The old [0,6] bound is not a bound on that index.
    const std::array<uint8_t, 3> Replacement =
        Variant == 3 ? std::array<uint8_t, 3>{0x83, 0xf8, 0x07}
        : StaleGuard ? std::array<uint8_t, 3>{0x83, 0xe8, 0x06}
                     : std::array<uint8_t, 3>{0x90, 0x90, 0x90};
    ASSERT_TRUE(
        Image.writeVA(Mutation->Addr, Replacement.data(), Replacement.size()));
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
    EXPECT_TRUE(Builder.i386GOTOFFGraphQueryIssuedForTesting());
    EXPECT_FALSE(Builder.i386GOTOFFGraphQueryBudgetExhaustedForTesting());
    EXPECT_TRUE(std::none_of(
        Low.JumpTables.begin(), Low.JumpTables.end(),
        [&](const auto &Table) { return Table.InsnAddr == Branch->Addr; }));
    // Failure of the second member must not publish the successful prefix of
    // a transaction that relied on both tables' provisional root removal.
    if (Variant != 1)
      EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
  }
}

TEST_F(JTE_X86_32, GOTOFFStackLoopRetainsAdjacentIndependentPointer) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFStackGroupObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_two_stack_tables");
  const auto *First = Image.findSymbol("jt_i386_gotoff_two_stack_first_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  const auto FunctionAddr = Function->Addr;
  const auto FunctionName = Function->Name;
  const auto FirstAddr = First->Addr;
  const auto *Owner = Image.getSectionFor(FirstAddr);
  ASSERT_NE(Owner, nullptr);
  ASSERT_EQ(Owner->VA, FirstAddr);
  ASSERT_EQ(Owner->Size, 56u);
  const auto ExtraSlot = FirstAddr + Owner->Size;
  const uint8_t *TargetBytes = Image.readVA(FirstAddr, 4);
  ASSERT_NE(TargetBytes, nullptr);
  const std::array<uint8_t, 4> Pointer{TargetBytes[0], TargetBytes[1],
                                       TargetBytes[2], TargetBytes[3]};
  size_t Changed = 0;
  for (auto &Segment : Image.Segments) {
    if (!Segment.contains(FirstAddr))
      continue;
    ASSERT_EQ(Segment.VA + Segment.Size, ExtraSlot);
    ASSERT_EQ(Segment.Data.size(), Segment.Size);
    Segment.Data.insert(Segment.Data.end(), Pointer.begin(), Pointer.end());
    Segment.Size += Pointer.size();
    Segment.FileSz += Pointer.size();
    ++Changed;
  }
  ASSERT_EQ(Changed, 1u);
  for (auto &Section : Image.Sections)
    if (Section.VA == FirstAddr) {
      Section.Size += Pointer.size();
      Section.FileSz += Pointer.size();
    }
  neverd::Symbol Independent;
  Independent.Name = "independent_case_pointer";
  Independent.Addr = ExtraSlot;
  Independent.Size = Pointer.size();
  Image.Symbols.push_back(std::move(Independent));
  ASSERT_TRUE(Image.CodePtrRelocSlots.insert(ExtraSlot).second);
  // The same physical section is not ownership permission for this separate
  // pointer object. Its reference keeps the shared case an independent root.
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low = Builder.build(Image, Decoder, FunctionAddr, FunctionName);
  ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  EXPECT_TRUE(Builder.i386GOTOFFGraphQueryIssuedForTesting());
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
}

TEST_F(JTE_X86_32, GOTOFFStackLoopRetainsReaderAfterSecondDispatch) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFStackGroupObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function =
      Image.findSymbol("jt_i386_gotoff_consumer_stack_tables");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  EXPECT_TRUE(Builder.i386GOTOFFGraphQueryIssuedForTesting());
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
}

TEST_F(JTE_X86_32, GOTOFFStackLoopDiscardsGroupOnEvidenceExhaustion) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFStackGroupObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_two_stack_tables");
  ASSERT_NE(Function, nullptr);
  for (size_t Budget : {size_t{0}, size_t{30000000}, size_t{60000000}}) {
    SCOPED_TRACE(Budget);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
    EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  }
}

TEST_F(JTE_X86_32, GOTOFFStackLoopFailsClosedOnDedicatedStackBudget) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFStackGroupObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_two_stack_tables");
  const auto *First = Image.findSymbol("jt_i386_gotoff_two_stack_first_branch");
  const auto *Second =
      Image.findSymbol("jt_i386_gotoff_two_stack_second_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);
  for (size_t Budget : {size_t{0}, size_t{1}}) {
    SCOPED_TRACE(Budget);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    // Keep the stage and candidate budgets unchanged: this exercises the
    // dedicated frame-analysis allowance used by the stack-loaded GOT base.
    Builder.setStackTableEvidenceBudgetForTesting(Budget);
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
    for (neverd::va_t Branch : {First->Addr, Second->Addr}) {
      SCOPED_TRACE(Branch);
      bool Retained = false;
      for (const auto &Block : Low.Blocks)
        for (const auto &Op : Block.Ops)
          Retained |= Op.Addr == Branch && Op.Opcode == neverd::NdOp::INDIR_BR;
      EXPECT_TRUE(Retained);
    }
  }
}

static void verifyGOTOFFStackGroupPublicationLifecycle(bool RevokeOwner) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFStackGroupObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_gotoff_two_stack_tables");
  const auto *FirstBranch =
      Image.findSymbol("jt_i386_gotoff_two_stack_first_branch");
  const auto *SecondBranch =
      Image.findSymbol("jt_i386_gotoff_two_stack_second_branch");
  const auto *FirstTable =
      Image.findSymbol("jt_i386_gotoff_two_stack_first_table");
  const auto *SecondTable =
      Image.findSymbol("jt_i386_gotoff_two_stack_second_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(FirstBranch, nullptr);
  ASSERT_NE(SecondBranch, nullptr);
  ASSERT_NE(FirstTable, nullptr);
  ASSERT_NE(SecondTable, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  if (RevokeOwner)
    Builder.setRevokePublishedJumpTableGroupOwnerForTesting(true);
  else
    Builder.setExhaustPublishedJumpTableGroupCommitTailForTesting(true);
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  const auto &State = Builder.jumpTableGroupLifecycleStateForTesting();
  ASSERT_EQ(State.PublishedMemberCount, 2u);
  if (RevokeOwner) {
    EXPECT_TRUE(State.OwnerRevocationInjected);
    EXPECT_EQ(State.OwnerCountBeforeRevocation, 2u);
    EXPECT_TRUE(State.OwnerRevocationClearedAllMembers);
    EXPECT_FALSE(State.CommitTailInjected);
    // Losing a suppression owner rejects this group for the rest of the
    // build. The real closure must remove both members and retain their
    // unresolved-jump identities rather than retrying the rejected proof.
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
    for (neverd::va_t Branch : {FirstBranch->Addr, SecondBranch->Addr}) {
      SCOPED_TRACE(Branch);
      EXPECT_EQ(Low.EverPublishedJumpTableBranchAddresses.count(Branch), 1u);
      EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(Branch), 1u);
      bool Retained = false;
      for (const auto &Block : Low.Blocks)
        for (const auto &Op : Block.Ops)
          Retained |= Op.Addr == Branch && Op.Opcode == neverd::NdOp::INDIR_BR;
      EXPECT_TRUE(Retained);
    }
    return;
  } else {
    EXPECT_TRUE(State.CommitTailInjected);
    EXPECT_TRUE(State.CommitTailRollbackClearedAllMembers);
    EXPECT_FALSE(State.OwnerRevocationInjected);
  }

  // Recovery after the one-shot resource fault does not replace the
  // intermediate cleanup assertions above: both the rollback and the replay
  // must succeed.
  ASSERT_EQ(Low.JumpTables.size(), 2u);
  std::set<neverd::va_t> Dispatches;
  for (const auto &Table : Low.JumpTables) {
    EXPECT_TRUE(Dispatches.insert(Table.InsnAddr).second);
    if (Table.InsnAddr == FirstBranch->Addr)
      EXPECT_EQ(Table.BaseAddr, FirstTable->Addr);
    else {
      EXPECT_EQ(Table.InsnAddr, SecondBranch->Addr);
      EXPECT_EQ(Table.BaseAddr, SecondTable->Addr);
    }
    EXPECT_TRUE(Table.HasDispatchSlotMap);
    EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6}));
    if (!Table.CaseLabels.empty())
      EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{0, 1, 2, 3, 4, 5, 6}));
    ASSERT_EQ(Table.Targets.size(), 7u);
    for (unsigned Slot = 0; Slot != 7; ++Slot) {
      const uint8_t *Bytes = Image.readVA(Table.BaseAddr + 4 * Slot, 4);
      ASSERT_NE(Bytes, nullptr);
      const uint32_t Target = uint32_t{Bytes[0]} | uint32_t{Bytes[1]} << 8 |
                              uint32_t{Bytes[2]} << 16 |
                              uint32_t{Bytes[3]} << 24;
      EXPECT_EQ(Table.Targets[Slot], Target);
    }
  }
  EXPECT_EQ(Dispatches,
            (std::set<neverd::va_t>{FirstBranch->Addr, SecondBranch->Addr}));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_32, GOTOFFStackLoopReplaysAfterPublishedCommitTailExhaustion) {
  ASSERT_NO_FATAL_FAILURE(
      verifyGOTOFFStackGroupPublicationLifecycle(/*RevokeOwner=*/false));
}

TEST_F(JTE_X86_32, GOTOFFStackLoopRevokesWholeGroupWhenOneOwnerIsLost) {
  ASSERT_NO_FATAL_FAILURE(
      verifyGOTOFFStackGroupPublicationLifecycle(/*RevokeOwner=*/true));
}

TEST_F(JTE_X86_32, GOTOFFPeeledLoopRequiresExactOwnerAndModel) {
  for (unsigned Variant = 0; Variant != 3; ++Variant) {
    SCOPED_TRACE(Variant);
    auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    auto &Image = *ImageOrErr;
    const auto *Function = Image.findSymbol("jt_i386_gotoff_peeled_loop");
    const auto *Storage = Image.findSymbol("jt_i386_gotoff_peeled_table");
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Storage, nullptr);
    const auto FunctionAddr = Function->Addr;
    const auto FunctionEnd = FunctionAddr + Function->Size;
    const auto StorageAddr = Storage->Addr;
    size_t Mutations = 0;
    if (Variant == 0) {
      // A sized object extending beyond its mapped owner cannot fall back to
      // an otherwise exact relocation-run boundary at the section end.
      for (auto &Symbol : Image.Symbols)
        if (Symbol.Name == "jt_i386_gotoff_peeled_table") {
          Symbol.Size += 4;
          ++Mutations;
        }
    } else if (Variant == 1) {
      for (auto It = Image.I386GOTPCFields.begin();
           It != Image.I386GOTPCFields.end();) {
        if (It->first >= FunctionAddr && It->first < FunctionEnd) {
          It = Image.I386GOTPCFields.erase(It);
          ++Mutations;
        } else {
          ++It;
        }
      }
    } else {
      for (auto &[Addr, Field] : Image.DataAddressRelocOperands)
        if (Addr >= FunctionAddr && Addr < FunctionEnd &&
            Field.TargetVA == StorageAddr) {
          Field.Kind = neverd::RelocatedAddressFieldKind::Generic;
          ++Mutations;
        }
    }
    ASSERT_EQ(Mutations, Variant == 2 ? 2u : 1u);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(Image, Decoder, FunctionAddr,
                                   "jt_i386_gotoff_peeled_loop");
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Builder.hasProvisionalRelativeEdgesForTesting());
  }
}

TEST_F(JTE_X86_32, DirectGOTOFFGroupsRetainDistinctTableBases) {
  auto ImageOrErr = neverd::loadBinary(
      (fs::path(TEST_OBJ_DIR) / "test_i386_direct_gotoff_group.o").string());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  for (bool Separate : {false, true}) {
    const std::string Name =
        Separate ? "jt_i386_direct_separate" : "jt_i386_direct_shared";
    SCOPED_TRACE(Name);
    const auto *Function = Image.findSymbol(Name);
    const auto *Table = Image.findSymbol(Name + "_table");
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Table, nullptr);
    ASSERT_EQ(Table->Size, 16u);
    std::set<neverd::va_t> ExpectedBases{Table->Addr};
    if (Separate) {
      const auto *Adjacent = Image.findSymbol(Name + "_adjacent");
      ASSERT_NE(Adjacent, nullptr);
      ASSERT_EQ(Adjacent->Addr, Table->Addr + Table->Size);
      ASSERT_EQ(Adjacent->Size, 16u);
      ExpectedBases.insert(Adjacent->Addr);
    }
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(Image, Decoder, Function->Addr, Name);
    ASSERT_EQ(Low.JumpTables.size(), 2u);
    std::set<neverd::va_t> Bases;
    for (const auto &TableInfo : Low.JumpTables) {
      Bases.insert(TableInfo.BaseAddr);
      if (Separate) {
        EXPECT_EQ(TableInfo.AuthenticatedTableLoads.size(), 1u);
        EXPECT_EQ(TableInfo.Targets.size(), 2u);
      } else {
        EXPECT_EQ(TableInfo.BaseAddr, Table->Addr);
        EXPECT_EQ(TableInfo.Targets.size(), 4u);
      }
    }
    EXPECT_EQ(Bases, ExpectedBases);
  }
}

TEST_F(JTE_X86_32, DenseMaskGroupKeepsPeeledAndAdjacentDispatches) {
  auto ImageOrErr = neverd::loadBinary(
      (fs::path(TEST_OBJ_DIR) / "test_i386_direct_gotoff_group.o").string());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_mask_group");
  const auto *First = Image.findSymbol("jt_i386_mask_group_first_table");
  const auto *Second = Image.findSymbol("jt_i386_mask_group_second_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);
  ASSERT_EQ(Second->Addr, First->Addr + 16);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  const auto &Proof =
      Builder.jumpTableGroupLifecycleStateForTesting().LastProof;
  ASSERT_EQ(Low.JumpTables.size(), 3u)
      << "stage=" << Proof.Stage << " branch=" << Proof.Branch
      << " members=" << Proof.MemberCount << " loads=" << Proof.TargetLoads
      << " roles=" << Proof.LoadRoles << " indices=" << Proof.IndexAlternatives
      << " width=" << Proof.IndexSize << " use-seq=" << Proof.IndexUseSeq
      << " defined-at-use=" << Proof.IndexDefinedAtUse
      << " guard-incomplete=" << Proof.GuardAnalysisIncomplete
      << " guard-rejected=" << Proof.GuardDomainRejected
      << " mask=" << Proof.MaskBound << " queried=" << Proof.MaskQueryIssued
      << " complete=" << Proof.MaskQueryComplete
      << " matched=" << Proof.MaskQueryMatched
      << " owner-slots=" << Proof.OwnerSlotCount
      << " permitted-slots=" << Proof.PermittedSlotCount
      << " owner-bases=" << Proof.OwnerBaseCount
      << " used-bases=" << Proof.UsedBaseCount;
  EXPECT_EQ(
      Builder.jumpTableGroupLifecycleStateForTesting().PublishedMemberCount,
      3u);
  unsigned FirstConsumers = 0;
  unsigned SecondConsumers = 0;
  for (const auto &Table : Low.JumpTables) {
    if (Table.BaseAddr == First->Addr)
      ++FirstConsumers;
    else {
      EXPECT_EQ(Table.BaseAddr, Second->Addr);
      ++SecondConsumers;
    }
    ASSERT_EQ(Table.Targets.size(), 4u);
    EXPECT_TRUE(Table.HasDispatchSlotMap);
    EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 1, 2, 3}));
    for (unsigned Slot = 0; Slot != 4; ++Slot) {
      const uint8_t *Bytes = Image.readVA(Table.BaseAddr + 4 * Slot, 4);
      ASSERT_NE(Bytes, nullptr);
      const uint32_t Target = uint32_t{Bytes[0]} | uint32_t{Bytes[1]} << 8 |
                              uint32_t{Bytes[2]} << 16 |
                              uint32_t{Bytes[3]} << 24;
      EXPECT_EQ(Table.Targets[Slot], Target);
    }
  }
  EXPECT_EQ(FirstConsumers, 2u);
  EXPECT_EQ(SecondConsumers, 1u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_32, DenseMaskGroupRejectsUnprovedSelectorPaths) {
  for (const char *Name :
       {"jt_i386_mask_bypass", "jt_i386_mask_overwrite",
        "jt_i386_mask_partial_write", "jt_i386_mask_sparse",
        "jt_i386_mask_decrement", "jt_i386_mask_partial_mask"}) {
    SCOPED_TRACE(Name);
    auto ImageOrErr = neverd::loadBinary(
        (fs::path(TEST_OBJ_DIR) / "test_i386_direct_gotoff_group.o").string());
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    const auto &Image = *ImageOrErr;
    const auto *Function = Image.findSymbol(Name);
    const auto *Branch = Image.findSymbol(std::string(Name) + "_first_branch");
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Branch, nullptr);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_EQ(
        Builder.jumpTableGroupLifecycleStateForTesting().PublishedMemberCount,
        0u);
    for (const auto &Table : Low.JumpTables)
      EXPECT_NE(Table.InsnAddr, Branch->Addr);
  }
}

TEST_F(JTE_X86_32, DenseMaskGroupRetainsIndependentRootsAndStorage) {
  for (const char *Name : {"jt_i386_mask_group", "jt_i386_mask_extra_slot",
                           "jt_i386_mask_independent_reader"}) {
    SCOPED_TRACE(Name);
    auto ImageOrErr = neverd::loadBinary(
        (fs::path(TEST_OBJ_DIR) / "test_i386_direct_gotoff_group.o").string());
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    auto &Image = *ImageOrErr;
    const auto *Function = Image.findSymbol(Name);
    const auto *First = Image.findSymbol(std::string(Name) + "_first_table");
    const auto *Load = Image.findSymbol(std::string(Name) + "_first_load");
    const auto *Branch = Image.findSymbol(std::string(Name) + "_first_branch");
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(First, nullptr);
    ASSERT_NE(Load, nullptr);
    ASSERT_NE(Branch, nullptr);
    const bool IndependentEntry =
        std::string_view(Name) == "jt_i386_mask_group";
    const bool IndependentReader =
        std::string_view(Name) == "jt_i386_mask_independent_reader";
    const std::set<neverd::va_t> IndependentRoots{Load->Addr};
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    if (IndependentEntry)
      Builder.setCrossFunctionContinuationRoots(&IndependentRoots);
    const auto Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_EQ(
        Builder.jumpTableGroupLifecycleStateForTesting().PublishedMemberCount,
        0u);
    for (const auto &Table : Low.JumpTables) {
      if (IndependentEntry)
        EXPECT_NE(Table.InsnAddr, Branch->Addr);
      if (IndependentReader)
        EXPECT_FALSE(Table.suppressesRelocationSlot(First->Addr));
    }
  }
}

TEST_F(JTE_X86_32, GOTOFFModuloPrefixReplaysEveryDispatchArm) {
  auto ImageOrErr = neverd::loadBinary(
      (fs::path(TEST_OBJ_DIR) / "test_i386_direct_gotoff_group.o").string());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  for (const char *Name : {"jt_i386_prefix_modulo", "jt_i386_prefix_bad_magic",
                           "jt_i386_prefix_bad_arm"}) {
    SCOPED_TRACE(Name);
    const auto *Function = Image.findSymbol(Name);
    const auto *Table = Image.findSymbol(std::string(Name) + "_table");
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Table, nullptr);
    ASSERT_EQ(Table->Size, 48u);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(Image, Decoder, Function->Addr, Name);
    if (std::string_view(Name) == "jt_i386_prefix_modulo") {
      ASSERT_EQ(Low.JumpTables.size(), 1u);
      EXPECT_EQ(Low.JumpTables.front().Targets.size(), 12u);
      EXPECT_EQ(Low.JumpTables.front().BaseAddr, Table->Addr);
      EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    } else {
      EXPECT_TRUE(Low.JumpTables.empty());
    }
  }
}

TEST_F(JTE_X86_32, DenseMaskGroupProvesAMemberThatReusesTheGOTRegister) {
  // jt_i386_mask_reused_base spills the GOT base, overwrites its register
  // between the second dispatch's `add %ecx, %ebx` and its `jmp *%ebx`, and
  // reloads it in the loop (x86o233_nestsw's inner dispatches).  Read as a
  // successor of every owner slot, the second dispatch's block would be
  // entered with that register overwritten; over its own table the group
  // proves all three members, and the two later rounds repeat the result.
  auto ImageOrErr = neverd::loadBinary(
      (fs::path(TEST_OBJ_DIR) / "test_i386_direct_gotoff_group.o").string());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Function = Image.findSymbol("jt_i386_mask_reused_base");
  const auto *First = Image.findSymbol("jt_i386_mask_reused_base_first_table");
  const auto *Second =
      Image.findSymbol("jt_i386_mask_reused_base_second_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 3u);
  EXPECT_EQ(
      Builder.jumpTableGroupLifecycleStateForTesting().PublishedMemberCount,
      3u);
  unsigned FirstConsumers = 0, SecondConsumers = 0;
  for (const auto &Table : Low.JumpTables) {
    (Table.BaseAddr == First->Addr ? FirstConsumers : SecondConsumers) += 1;
    EXPECT_TRUE(Table.BaseAddr == First->Addr ||
                Table.BaseAddr == Second->Addr);
    EXPECT_EQ(Table.Targets.size(), 4u);
  }
  EXPECT_EQ(FirstConsumers, 2u);
  EXPECT_EQ(SecondConsumers, 1u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_32, GOTOFFPrivateFrameSpillSurvivesOnlyNonEscapingCalls) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Private =
      Image.findSymbol("jt_i386_gotoff_private_spill_calls");
  const neverd::Symbol *PrivateBranch =
      Image.findSymbol("jt_i386_gotoff_private_spill_calls_branch");
  const neverd::Symbol *Escaped =
      Image.findSymbol("jt_i386_gotoff_escaped_spill_call");
  const neverd::Symbol *EscapedBranch =
      Image.findSymbol("jt_i386_gotoff_escaped_spill_call_branch");
  ASSERT_NE(Private, nullptr);
  ASSERT_NE(PrivateBranch, nullptr);
  ASSERT_NE(Escaped, nullptr);
  ASSERT_NE(EscapedBranch, nullptr);

  auto Build = [&](const neverd::Symbol &Function) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function.Addr, Function.Name);
  };
  auto HasOpcodeAt = [](const neverd::LowFunc &Low, neverd::va_t Address,
                        neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Address && Op.Opcode == Opcode)
          return true;
    return false;
  };

  const neverd::LowFunc PrivateLow = Build(*Private);
  ASSERT_EQ(PrivateLow.JumpTables.size(), 1u);
  EXPECT_EQ(PrivateLow.JumpTables.front().InsnAddr, PrivateBranch->Addr);
  EXPECT_EQ(PrivateLow.JumpTables.front().Targets.size(), 2u);
  EXPECT_TRUE(
      HasOpcodeAt(PrivateLow, PrivateBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(
      HasOpcodeAt(PrivateLow, PrivateBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(PrivateLow.UnsafeIndirectBranchAddresses.count(PrivateBranch->Addr),
            0u);

  const neverd::LowFunc EscapedLow = Build(*Escaped);
  EXPECT_TRUE(EscapedLow.JumpTables.empty());
  EXPECT_TRUE(
      HasOpcodeAt(EscapedLow, EscapedBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(
      HasOpcodeAt(EscapedLow, EscapedBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(EscapedLow.UnsafeIndirectBranchAddresses.count(EscapedBranch->Addr),
            1u)
      << "an escaped GOT-base spill remains an opaque indirect branch";
  EXPECT_EQ(EscapedLow.EverPublishedJumpTableBranchAddresses.count(
                EscapedBranch->Addr),
            1u)
      << "the negative must fail during expanded-graph replay, not before the "
         "table shape is exercised";
}

static neverd::BinaryImage
makeI386GOTOFFAbsoluteLabelLoop(bool InsertMemoryClobber = false) {
  constexpr neverd::va_t FunctionVA = 0;
  constexpr neverd::va_t FunctionEnd = 0x40;
  constexpr neverd::va_t TableVA = FunctionEnd;
  constexpr neverd::va_t GOTPCFieldVA = 0xd;
  constexpr neverd::va_t GOTOFFFieldVA = 0x3a;
  constexpr std::array<neverd::va_t, 6> Targets{0x25, 0x27, 0x29,
                                                0x2b, 0x2d, 0x2f};

  neverd::BinaryImage Image;
  Image.Arch = neverd::Arch::X86;
  Image.Bits = neverd::Bitness::Bits32;
  Image.Format = neverd::BinaryFormat::ELF;
  Image.IsRelocatable = true;
  Image.Entry = FunctionVA;

  neverd::Segment Text;
  Text.Name = ".text";
  Text.VA = FunctionVA;
  Text.Size = FunctionEnd;
  Text.FileSz = FunctionEnd;
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Text.Data = {0x55, 0x89, 0xe5, 0x83, 0xec, 0x08, 0xe8, 0x00, 0x00, 0x00, 0x00,
               0x58, 0x05, 0xf5, 0xff, 0xff, 0xff, 0x89, 0x45, 0xfc, 0x8b, 0x45,
               0x08, 0x31, 0xd2, 0xb9, 0x06, 0x00, 0x00, 0x00, 0xf7, 0xf1, 0x89,
               0x55, 0xf8, 0xeb, 0x0c, 0xeb, 0x0a, 0xeb, 0x08, 0xeb, 0x06, 0xeb,
               0x04, 0xeb, 0x02, 0xeb, 0x00, 0x8b, 0x45, 0xfc, 0x8b, 0x4d, 0xf8,
               0x8b, 0x84, 0x88, 0x40, 0x00, 0x00, 0x00, 0xff, 0xe0};
  if (InsertMemoryClobber) {
    // Replace the jump to the shared dispatch with `rep stosb`.  The divisor
    // leaves ECX equal to six, so this is a real opaque memory write before
    // control falls through the first case stub to the same dispatch.
    Text.Data[0x23] = 0xf3;
    Text.Data[0x24] = 0xaa;
  }
  Image.Segments.push_back(std::move(Text));

  neverd::Segment Data;
  Data.Name = ".data.rel.ro";
  Data.VA = TableVA;
  Data.Size = Targets.size() * sizeof(uint32_t);
  Data.FileSz = Data.Size;
  Data.Flags = neverd::SegmentFlags::Readable;
  for (neverd::va_t Target : Targets)
    for (unsigned Byte = 0; Byte < sizeof(uint32_t); ++Byte)
      Data.Data.push_back(static_cast<uint8_t>(Target >> (Byte * 8)));
  Image.Segments.push_back(std::move(Data));

  neverd::Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = FunctionVA;
  TextSection.Size = FunctionEnd;
  TextSection.FileSz = FunctionEnd;
  TextSection.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Image.Sections.push_back(std::move(TextSection));

  neverd::Section DataSection;
  DataSection.Name = ".data.rel.ro";
  DataSection.VA = TableVA;
  DataSection.Size = Targets.size() * sizeof(uint32_t);
  DataSection.FileSz = DataSection.Size;
  DataSection.Flags = neverd::SegmentFlags::Readable;
  Image.Sections.push_back(std::move(DataSection));

  neverd::Symbol Function =
      neverd::Symbol::makeFunc(FunctionVA, FunctionEnd - FunctionVA);
  Function.Name = "i386_gotoff_absolute_label_loop";
  Image.Symbols.push_back(std::move(Function));
  Image.KnownCodeRanges.emplace_back(FunctionVA, FunctionEnd);
  Image.I386GOTPCFields.emplace(
      GOTPCFieldVA, neverd::AppliedI386GOTPCField{.EncodedValue = 0xfffffff5,
                                                  .ExpectedPCValue = 0xb});
  Image.DataAddressRelocOperands.emplace(
      GOTOFFFieldVA,
      neverd::RelocatedAddressField{
          .EncodedValue = TableVA,
          .TargetVA = TableVA,
          .Width = sizeof(uint32_t),
          .TargetOwnerVA = TableVA,
          .Kind = neverd::RelocatedAddressFieldKind::I386ELFGOTOFF});
  for (size_t I = 0; I < Targets.size(); ++I)
    Image.CodePtrRelocSlots.insert(TableVA + I * sizeof(uint32_t));
  return Image;
}

TEST_F(JTE_X86_32,
       GOTOFFPrivateSpillSurvivesDivPreconditionAndAbsoluteLabelRoots) {
  neverd::BinaryImage Image = makeI386GOTOFFAbsoluteLabelLoop();
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Image.Entry,
                                            "i386_gotoff_absolute_label_loop");

  ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  ASSERT_TRUE(lowFunctionHasIntrinsic(
      Low, neverd::Intrinsic::X86RequireDivPrecondition));
  EXPECT_TRUE(Builder.i386GOTOFFGraphQueryIssuedForTesting());
  EXPECT_FALSE(Builder.i386GOTOFFGraphQueryBudgetExhaustedForTesting());
  EXPECT_EQ(Low.EverPublishedJumpTableBranchAddresses.count(0x3e), 1u);
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().InsnAddr, 0x3eu);
  EXPECT_EQ(Low.JumpTables.front().Targets,
            (std::vector<neverd::va_t>{0x25, 0x27, 0x29, 0x2b, 0x2d, 0x2f}));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(0x3e), 0u);
}

TEST_F(JTE_X86_32, GOTOFFPrivateSpillRejectsMemoryWritingStringIntrinsic) {
  neverd::BinaryImage Image = makeI386GOTOFFAbsoluteLabelLoop(
      /*InsertMemoryClobber=*/true);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(
      Image, Decoder, Image.Entry, "i386_gotoff_opaque_memory_intrinsic");

  ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  ASSERT_TRUE(lowFunctionHasIntrinsic(
      Low, neverd::Intrinsic::X86RequireDivPrecondition));
  ASSERT_TRUE(lowFunctionHasIntrinsic(Low, neverd::Intrinsic::X86RepStosState));
  EXPECT_TRUE(Builder.i386GOTOFFGraphQueryIssuedForTesting());
  EXPECT_FALSE(Builder.i386GOTOFFGraphQueryBudgetExhaustedForTesting());
  EXPECT_TRUE(Low.EverPublishedJumpTableBranchAddresses.empty());
  EXPECT_TRUE(Low.JumpTables.empty());
  // The jump reads labels of its own function, which no call could reach: it
  // stays a branch without a proved target.
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 1u);
}

TEST_F(JTE_X86_32, TLSDescWriterFootprintInvalidatesOnlyOverlappingGOTPCField) {
  auto ImageOrErr = neverd::loadBinary(i386RelocationWriterFootprintObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Overlap =
      Image.findSymbol("jt_i386_gotoff_tls_desc_overlap");
  const neverd::Symbol *OverlapRecord =
      Image.findSymbol("jt_i386_gotoff_tls_desc_overlap_record");
  const neverd::Symbol *OverlapField =
      Image.findSymbol("jt_i386_gotoff_tls_desc_overlap_field");
  const neverd::Symbol *OverlapBranch =
      Image.findSymbol("jt_i386_gotoff_tls_desc_overlap_branch");
  const neverd::Symbol *NonOverlap =
      Image.findSymbol("jt_i386_gotoff_tls_desc_nonoverlap");
  const neverd::Symbol *NonOverlapRecord =
      Image.findSymbol("jt_i386_gotoff_tls_desc_nonoverlap_record");
  const neverd::Symbol *NonOverlapField =
      Image.findSymbol("jt_i386_gotoff_tls_desc_nonoverlap_field");
  const neverd::Symbol *NonOverlapBranch =
      Image.findSymbol("jt_i386_gotoff_tls_desc_nonoverlap_branch");
  ASSERT_NE(Overlap, nullptr);
  ASSERT_NE(OverlapRecord, nullptr);
  ASSERT_NE(OverlapField, nullptr);
  ASSERT_NE(OverlapBranch, nullptr);
  ASSERT_NE(NonOverlap, nullptr);
  ASSERT_NE(NonOverlapRecord, nullptr);
  ASSERT_NE(NonOverlapField, nullptr);
  ASSERT_NE(NonOverlapBranch, nullptr);
  ASSERT_EQ(OverlapRecord->Addr + 4, OverlapField->Addr)
      << "R_386_TLS_DESC writes the four-byte word at r_offset+4";
  ASSERT_LE(NonOverlapRecord->Addr + 8, NonOverlapField->Addr)
      << "the positive control's biased writer footprint must stay disjoint";

  EXPECT_EQ(Image.AmbiguousI386GOTPCFields.count(OverlapField->Addr), 1u);
  EXPECT_EQ(Image.I386GOTPCFields.count(OverlapField->Addr), 0u)
      << "a biased overlapping writer must suppress exact GOTPC provenance";
  EXPECT_EQ(Image.AmbiguousI386GOTPCFields.count(NonOverlapField->Addr), 0u);
  EXPECT_EQ(Image.I386GOTPCFields.count(NonOverlapField->Addr), 1u)
      << "a disjoint TLS descriptor relocation cannot taint the GOTPC field";

  auto Recover = [&](const neverd::Symbol &Function) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::X86));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function.Addr, Function.Name);
  };
  auto HasOpcodeAt = [](const neverd::LowFunc &Low, neverd::va_t Addr,
                        neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };

  // The descriptor's word is the immediate of the add that forms the GOT
  // base, and the loader applies no descriptor: the add is reported as it
  // stands and the dispatch behind it is not reached.
  const neverd::LowFunc Ambiguous = Recover(*Overlap);
  EXPECT_TRUE(Ambiguous.JumpTables.empty());
  EXPECT_EQ(Image.UnappliedCodeRelocations.count(OverlapField->Addr), 1u);
  EXPECT_TRUE(std::find(Ambiguous.UnsupportedInstructionAddresses.begin(),
                        Ambiguous.UnsupportedInstructionAddresses.end(),
                        OverlapField->Addr - 2) !=
              Ambiguous.UnsupportedInstructionAddresses.end());
  EXPECT_FALSE(
      HasOpcodeAt(Ambiguous, OverlapBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Ambiguous.EverPublishedJumpTableBranchAddresses.count(
                OverlapBranch->Addr),
            0u);

  const neverd::LowFunc Exact = Recover(*NonOverlap);
  ASSERT_EQ(Exact.JumpTables.size(), 1u);
  EXPECT_EQ(Exact.JumpTables.front().Targets.size(), 2u);
  EXPECT_TRUE(
      HasOpcodeAt(Exact, NonOverlapBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(
      HasOpcodeAt(Exact, NonOverlapBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Exact.UnsafeIndirectBranchAddresses.count(NonOverlapBranch->Addr),
            0u);
}

TEST_F(JTE_X86_32,
       TLSDescWriterFootprintInvalidatesOnlyOverlappingGOTOFFField) {
  auto ImageOrErr = neverd::loadBinary(i386RelocationWriterFootprintObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *OverlapRecord =
      Image.findSymbol("jt_i386_tls_desc_gotoff_overlap_record");
  const neverd::Symbol *OverlapField =
      Image.findSymbol("jt_i386_tls_desc_gotoff_overlap_field");
  const neverd::Symbol *OverlapTarget =
      Image.findSymbol("jt_i386_gotoff_tls_desc_overlap_table");
  const neverd::Symbol *NonOverlapRecord =
      Image.findSymbol("jt_i386_tls_desc_gotoff_nonoverlap_record");
  const neverd::Symbol *NonOverlapField =
      Image.findSymbol("jt_i386_tls_desc_gotoff_nonoverlap_field");
  const neverd::Symbol *NonOverlapTarget =
      Image.findSymbol("jt_i386_gotoff_tls_desc_nonoverlap_table");
  ASSERT_NE(OverlapRecord, nullptr);
  ASSERT_NE(OverlapField, nullptr);
  ASSERT_NE(OverlapTarget, nullptr);
  ASSERT_NE(NonOverlapRecord, nullptr);
  ASSERT_NE(NonOverlapField, nullptr);
  ASSERT_NE(NonOverlapTarget, nullptr);
  ASSERT_EQ(OverlapRecord->Addr + 4, OverlapField->Addr);
  ASSERT_LE(NonOverlapRecord->Addr + 8, NonOverlapField->Addr);

  auto Read32 = [&](neverd::va_t Addr) -> std::optional<uint32_t> {
    const uint8_t *Bytes = Image.readVA(Addr, 4);
    if (!Bytes)
      return std::nullopt;
    uint32_t Value = 0;
    std::memcpy(&Value, Bytes, sizeof(Value));
    return Value;
  };
  ASSERT_EQ(Read32(OverlapField->Addr),
            std::optional<uint32_t>(static_cast<uint32_t>(OverlapTarget->Addr)))
      << "ambiguity suppresses provenance, not the supported GOTOFF write";
  ASSERT_EQ(
      Read32(NonOverlapField->Addr),
      std::optional<uint32_t>(static_cast<uint32_t>(NonOverlapTarget->Addr)));

  EXPECT_EQ(Image.AmbiguousI386GOTOFFFields.count(OverlapField->Addr), 1u);
  EXPECT_EQ(Image.DataPtrRelocSlots.count(OverlapField->Addr), 0u);
  EXPECT_EQ(Image.DataPtrRelocTargetOwners.count(OverlapField->Addr), 0u);
  EXPECT_EQ(Image.DataAddressRelocOperands.count(OverlapField->Addr), 0u)
      << "the TLS descriptor's biased P+4 write overlaps this exact field";
  EXPECT_EQ(Image.AmbiguousI386GOTOFFFields.count(NonOverlapField->Addr), 0u);
  EXPECT_EQ(Image.DataPtrRelocSlots.count(NonOverlapField->Addr), 1u);
  const neverd::Section *NonOverlapTargetOwner =
      Image.getSectionFor(NonOverlapTarget->Addr);
  ASSERT_NE(NonOverlapTargetOwner, nullptr);
  const auto RecordedOwner =
      Image.DataPtrRelocTargetOwners.find(NonOverlapField->Addr);
  ASSERT_NE(RecordedOwner, Image.DataPtrRelocTargetOwners.end());
  EXPECT_EQ(RecordedOwner->second, NonOverlapTargetOwner->VA);
  EXPECT_EQ(Image.DataAddressRelocOperands.count(NonOverlapField->Addr), 0u)
      << "data-resident GOTOFF is recorded as a pointer-table slot rather "
         "than an instruction operand";
}

TEST_F(JTE_X86_32, SameI386FieldWithMultipleValueRelocationsStaysOpaque) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict");
  const neverd::Symbol *PC =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_pc");
  const neverd::Symbol *Field =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_field");
  const neverd::Symbol *Bias = Image.findSymbol("jt_i386_gotpc_conflict_bias");
  const neverd::Symbol *TextBase = Image.findSymbol("jt_i386_gotpc_text_base");
  const neverd::Symbol *AmbiguousBranch =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_ambiguous_branch");
  const neverd::Symbol *CallbackBranch =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_callback_branch");
  const neverd::Symbol *ValidBranch =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_valid_branch");
  const neverd::Symbol *ZeroBase =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_zero_base");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(PC, nullptr);
  ASSERT_NE(Field, nullptr);
  ASSERT_NE(Bias, nullptr);
  ASSERT_NE(TextBase, nullptr);
  ASSERT_NE(AmbiguousBranch, nullptr);
  ASSERT_NE(CallbackBranch, nullptr);
  ASSERT_NE(ValidBranch, nullptr);
  ASSERT_NE(ZeroBase, nullptr);
  ASSERT_NE(Bias->Addr, TextBase->Addr)
      << "the nonzero symbol offset distinguishes original-addend semantics "
         "from sequential relocation write-back";
  EXPECT_EQ(Image.AmbiguousI386GOTPCFields.count(Field->Addr), 1u);
  EXPECT_EQ(Image.I386GOTPCFields.count(Field->Addr), 0u)
      << "a multiply-owned field is a negative certificate, never an "
         "authenticated GOTPC model";
  EXPECT_EQ(Image.CodeAddressRelocOperands.count(Field->Addr), 0u);
  EXPECT_EQ(Image.DataAddressRelocOperands.count(Field->Addr), 0u);
  EXPECT_EQ(Image.CodePtrRelocSlots.count(Field->Addr), 0u);
  EXPECT_EQ(Image.DataPtrRelocSlots.count(Field->Addr), 0u);
  EXPECT_EQ(Image.CodeRefTargets.count(Bias->Addr), 0u)
      << "the first R_386_32 writer cannot leave exact provenance behind";

  const uint8_t *FieldBytes = Image.readVA(Field->Addr, 4);
  ASSERT_NE(FieldBytes, nullptr);
  uint32_t AppliedField = 0;
  std::memcpy(&AppliedField, FieldBytes, sizeof(AppliedField));
  // ld.lld evaluates the last R_386_GOTPC as GOT + A - P, where A is
  // the original section addend, regardless of the preceding R_386_32.
  // The loader deliberately models GOT as zero, so this is the exact linked
  // formula normalized by subtracting the linked GOT base.
  const uint32_t LLDModelZeroEncoded =
      static_cast<uint32_t>(TextBase->Addr - PC->Addr - Bias->Addr);
  EXPECT_EQ(AppliedField, LLDModelZeroEncoded)
      << "each REL must consume the original section addend; the last "
         "R_386_GOTPC write must match ld.lld under the loader's model-zero "
         "GOT convention, rather than consume the preceding R_386_32 result";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_FALSE(Builder.hasPendingI386GOTPCAmbiguityForTesting())
      << "the stable graph replays the exact MayDepend query and commits the "
         "semantic ambiguity certificate without an incomplete carry";

  const neverd::LowOp *DecodedAdd = nullptr;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      if (Op.Addr != PC->Addr + 1 || Op.Opcode != neverd::NdOp::INT_ADD)
        continue;
      bool HasLLDImmediate = false;
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const neverd::NdVar &Input = Op.Inputs[I];
        HasLLDImmediate |=
            Input.isConst() && Input.Size == 4 &&
            static_cast<uint32_t>(Input.Offset) == LLDModelZeroEncoded;
      }
      if (HasLLDImmediate)
        DecodedAdd = &Op;
    }
  EXPECT_NE(DecodedAdd, nullptr)
      << "the lifted add immediate must match the model-zero ld.lld formula";
  const bool ZeroBaseDecoded = std::any_of(
      Low.Blocks.begin(), Low.Blocks.end(), [&](const neverd::LowBlock &Block) {
        return std::any_of(
            Block.Ops.begin(), Block.Ops.end(),
            [&](const neverd::LowOp &Op) { return Op.Addr == ZeroBase->Addr; });
      });
  EXPECT_TRUE(ZeroBaseDecoded)
      << "the fourth-argument diamond must retain the zero-base arm that "
         "distinguishes MayDepend from MustEqual";

  EXPECT_TRUE(std::none_of(
      Low.RelocatedInstructionScalarModelOccurrences.begin(),
      Low.RelocatedInstructionScalarModelOccurrences.end(),
      [&](const auto &Model) { return Model.FieldVA == Field->Addr; }))
      << "a multiply-owned REL field cannot authenticate GOT-base zero";

  auto HasOpcodeAt = [&](neverd::va_t Addr, neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  EXPECT_TRUE(HasOpcodeAt(AmbiguousBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(AmbiguousBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(AmbiguousBranch->Addr), 1u);
  EXPECT_EQ(
      Low.EverPublishedJumpTableBranchAddresses.count(AmbiguousBranch->Addr),
      0u)
      << "the ambiguous branch must never publish a provisional table";

  EXPECT_TRUE(HasOpcodeAt(CallbackBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(HasOpcodeAt(CallbackBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(CallbackBranch->Addr), 0u)
      << "complete ambiguity is local semantic evidence, not stage-wide "
         "incompleteness";

  const auto ValidTable = std::find_if(
      Low.JumpTables.begin(), Low.JumpTables.end(),
      [&](const auto &Table) { return Table.InsnAddr == ValidBranch->Addr; });
  ASSERT_NE(ValidTable, Low.JumpTables.end());
  EXPECT_EQ(ValidTable->Targets.size(), 2u);
  EXPECT_TRUE(HasOpcodeAt(ValidBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(ValidBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(ValidBranch->Addr), 0u);
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 1u);
}

TEST_F(JTE_X86_32,
       MultiplyOwnedI386GOTOFFDisplacementStaysOccurrenceLocalAndOpaque) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_displacement_conflict");
  const neverd::Symbol *Field =
      Image.findSymbol("jt_i386_gotoff_displacement_conflict_field");
  const neverd::Symbol *Branch =
      Image.findSymbol("jt_i386_gotoff_displacement_conflict_branch");
  const neverd::Symbol *Callback =
      Image.findSymbol("jt_i386_gotoff_displacement_conflict_callback_branch");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_i386_gotoff_displacement_conflict_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Field, nullptr);
  ASSERT_NE(Branch, nullptr);
  ASSERT_NE(Callback, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 2u * 4u);
  const uint8_t *FieldBytes = Image.readVA(Field->Addr, 4);
  ASSERT_NE(FieldBytes, nullptr);
  uint32_t AppliedField = 0;
  std::memcpy(&AppliedField, FieldBytes, sizeof(AppliedField));
  EXPECT_EQ(AppliedField, static_cast<uint32_t>(Table->Addr))
      << "all relocation writers must still be applied from the original "
         "REL addend";
  EXPECT_EQ(Image.DataAddressRelocOperands.count(Field->Addr), 0u)
      << "multiply-owned displacement bytes cannot publish positive address "
         "provenance";
  EXPECT_EQ(Image.AmbiguousI386GOTOFFFields.count(Field->Addr), 1u)
      << "the exact field/span must retain a negative GOTOFF certificate";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_GT(Builder.i386GOTOFFTombstoneLookupCountForTesting(), 0u);

  auto HasOpcodeAt = [&](neverd::va_t Addr, neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(HasOpcodeAt(Branch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(Branch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(Branch->Addr), 1u);
  EXPECT_EQ(Low.EverPublishedJumpTableBranchAddresses.count(Branch->Addr), 0u);

  EXPECT_TRUE(HasOpcodeAt(Callback->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(HasOpcodeAt(Callback->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(Callback->Addr), 0u)
      << "the negative field certificate must not become function-wide "
         "incompleteness";

  neverd::Decoder ExhaustedDecoder;
  ASSERT_TRUE(ExhaustedDecoder.init(neverd::Arch::X86));
  neverd::CFGBuilder ExhaustedBuilder;
  ExhaustedBuilder.setI386GOTOFFProposalEvidenceBudgetForTesting(0);
  const neverd::LowFunc Exhausted = ExhaustedBuilder.build(
      Image, ExhaustedDecoder, Function->Addr, Function->Name);
  auto ExhaustedHasOpcodeAt = [&](neverd::va_t Addr, neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Exhausted.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  EXPECT_TRUE(Exhausted.JumpTables.empty());
  EXPECT_TRUE(ExhaustedHasOpcodeAt(Branch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(ExhaustedHasOpcodeAt(Branch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Exhausted.UnsafeIndirectBranchAddresses.count(Branch->Addr), 1u);
  EXPECT_TRUE(ExhaustedHasOpcodeAt(Callback->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Exhausted.UnsafeIndirectBranchAddresses.count(Callback->Addr), 0u);
  EXPECT_GT(ExhaustedBuilder.i386GOTOFFTombstoneLookupCountForTesting(), 0u)
      << "the user-controlled nested proof budget cannot suppress the "
         "separately metered exact-field lookup";

  neverd::Decoder LookupExhaustedDecoder;
  ASSERT_TRUE(LookupExhaustedDecoder.init(neverd::Arch::X86));
  neverd::CFGBuilder LookupExhaustedBuilder;
  LookupExhaustedBuilder.setIncompleteBranchMarkerEvidenceBudgetForTesting(6);
  const neverd::LowFunc LookupExhausted = LookupExhaustedBuilder.build(
      Image, LookupExhaustedDecoder, Function->Addr, Function->Name);
  auto LookupExhaustedHasOpcodeAt = [&](neverd::va_t Addr,
                                        neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : LookupExhausted.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  EXPECT_EQ(LookupExhaustedBuilder.i386GOTOFFTombstoneLookupCountForTesting(),
            0u)
      << "two discovery generations reserve the empty-set marker first; the "
         "exact field lookup must not execute after exhausting the shared "
         "account";
  EXPECT_TRUE(LookupExhausted.JumpTables.empty());
  EXPECT_TRUE(LookupExhaustedHasOpcodeAt(Branch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(
      LookupExhaustedHasOpcodeAt(Branch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(LookupExhausted.UnsafeIndirectBranchAddresses.count(Branch->Addr),
            1u);
}

static fs::path i386GOTOFFUnprovedBaseObj() {
  return fs::path(TEST_OBJ_DIR) / "test_i386_gotoff_unproved_base.o";
}

/// The labels the four-byte words \p Slots of the table at \p Table hold, in
/// address order.
static std::vector<neverd::va_t>
labelsHeldAt(const neverd::BinaryImage &Image, neverd::va_t Table,
             std::initializer_list<unsigned> Slots) {
  std::vector<neverd::va_t> Labels;
  for (unsigned Slot : Slots) {
    uint32_t Word = 0;
    if (const uint8_t *Bytes = Image.readVA(Table + Slot * 4, sizeof(Word)))
      std::memcpy(&Word, Bytes, sizeof(Word));
    Labels.push_back(Word);
  }
  std::sort(Labels.begin(), Labels.end());
  return Labels;
}

// A dispatch over this function's own `case@GOTOFF` words keeps its indirect
// branch when the GOT base proof is lost for good, and a function-pointer table
// read the same way still tail calls.
TEST_F(JTE_X86_32, UnprovedI386GOTOFFDispatchOverOwnLabelsIsNoTailCall) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFUnprovedBaseObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_spilled_base");
  const neverd::Symbol *Branch =
      Image.findSymbol("jt_i386_gotoff_spilled_base_branch");
  const neverd::Symbol *Callback =
      Image.findSymbol("jt_i386_gotoff_callback_tail");
  const neverd::Symbol *CallbackBranch =
      Image.findSymbol("jt_i386_gotoff_callback_tail_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Branch, nullptr);
  ASSERT_NE(Callback, nullptr);
  ASSERT_NE(CallbackBranch, nullptr);

  auto HasOpcodeAt = [](const neverd::LowFunc &Low, neverd::va_t Addr,
                        neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Switch =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  // The store through an unbounded index can write the spilled GOT base, so
  // no table is recovered ...
  EXPECT_TRUE(Switch.JumpTables.empty());
  // ... and the jump among this function's labels is not called through: it
  // goes to the label its value names.
  EXPECT_TRUE(HasOpcodeAt(Switch, Branch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(Switch, Branch->Addr, neverd::NdOp::INDIR_CALL));
  const neverd::Symbol *Table =
      Image.findSymbol("jt_i386_gotoff_spilled_table");
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Switch.ValueDispatches.size(), 1u);
  const neverd::JumpTable &Dispatch = Switch.ValueDispatches.front();
  EXPECT_TRUE(Dispatch.ValueDispatch);
  EXPECT_TRUE(Dispatch.MutatedUnsafe);
  EXPECT_FALSE(Dispatch.HasBaseAddr);
  EXPECT_EQ(Dispatch.InsnAddr, Branch->Addr);
  EXPECT_EQ(Dispatch.Targets, labelsHeldAt(Image, Table->Addr, {0, 1, 2, 3}));
  ASSERT_EQ(Dispatch.CaseLabels.size(), Dispatch.Targets.size());
  for (size_t Case = 0; Case < Dispatch.Targets.size(); ++Case)
    EXPECT_EQ(static_cast<neverd::va_t>(Dispatch.CaseLabels[Case]),
              Dispatch.Targets[Case]);

  const neverd::LowFunc Tail =
      Builder.build(Image, Decoder, Callback->Addr, Callback->Name);
  EXPECT_TRUE(
      HasOpcodeAt(Tail, CallbackBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(HasOpcodeAt(Tail, CallbackBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Tail.UnsafeIndirectBranchAddresses.empty());
  EXPECT_TRUE(Tail.ValueDispatches.empty());
}

// Every label is a candidate of a dispatch by value, but a jump reads one
// table and cannot continue where the code reads a register its caller keeps
// and no path to the jump has written.
TEST_F(JTE_X86_32, ADispatchByValueKeepsTheLabelsItsJumpCanTake) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFUnprovedBaseObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_two_tables");
  const neverd::Symbol *First =
      Image.findSymbol("jt_i386_gotoff_two_tables_first");
  const neverd::Symbol *Second =
      Image.findSymbol("jt_i386_gotoff_two_tables_second");
  const neverd::Symbol *FirstTable =
      Image.findSymbol("jt_i386_gotoff_two_tables_first_table");
  const neverd::Symbol *SecondTable =
      Image.findSymbol("jt_i386_gotoff_two_tables_second_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);
  ASSERT_NE(FirstTable, nullptr);
  ASSERT_NE(SecondTable, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  ASSERT_EQ(Low.ValueDispatches.size(), 2u);
  for (const neverd::JumpTable &Dispatch : Low.ValueDispatches) {
    ASSERT_TRUE(Dispatch.InsnAddr == First->Addr ||
                Dispatch.InsnAddr == Second->Addr);
    if (Dispatch.InsnAddr == First->Addr)
      // The word between names the top of the loop, which adds %ebx.
      EXPECT_EQ(Dispatch.Targets,
                labelsHeldAt(Image, FirstTable->Addr, {0, 2}));
    else
      EXPECT_EQ(Dispatch.Targets,
                labelsHeldAt(Image, SecondTable->Addr, {0, 1}));
  }
}

TEST_F(JTE_X86_32, I386GOTPCReplayRetiresOnlyTheExactQueryKey) {
  using Key = neverd::detail::I386GOTOFFAmbiguityReplayKey;
  const neverd::va_t Branch = 0x1000;
  const Key First = std::make_tuple(Branch, 0x1010, 2, 0, 0x2000);
  const Key Second = std::make_tuple(Branch, 0x1020, 4, 1, 0x3000);
  std::set<Key> Pending{First, Second};
  std::set<Key> Replayed{Second};

  neverd::detail::retireReplayedI386GOTPCAmbiguities(Pending, Replayed);
  EXPECT_EQ(Pending.size(), 1u);
  EXPECT_EQ(Pending.count(First), 1u)
      << "a completed sibling query on the same branch cannot retire a "
         "different pending use";
  EXPECT_EQ(Pending.count(Second), 0u);

  Replayed = {First};
  neverd::detail::retireReplayedI386GOTPCAmbiguities(Pending, Replayed);
  EXPECT_TRUE(Pending.empty());

  const neverd::va_t OtherBranch = 0x4000;
  const Key SameBranchFirst = std::make_tuple(Branch, 0x1030, 6, 0, 0x5000);
  const Key SameBranchSecond = std::make_tuple(Branch, 0x1040, 8, 1, 0x6000);
  const Key Other = std::make_tuple(OtherBranch, 0x4010, 2, 0, 0x7000);
  Pending = {SameBranchFirst, SameBranchSecond, Other};
  Replayed.clear();
  const std::set<neverd::va_t> SafelyPublished{Branch};
  neverd::detail::retireReplayedI386GOTPCAmbiguities(Pending, Replayed,
                                                     &SafelyPublished);
  EXPECT_EQ(Pending.size(), 1u);
  EXPECT_EQ(Pending.count(Other), 1u)
      << "a stable validated table retires every old key only for its own "
         "branch";
}

TEST_F(JTE_X86_32, I386GOTOFFProposalRootCacheSeparatesSiblingCandidates) {
  using Key = neverd::detail::I386GOTOFFProposalRootCacheKey;
  const neverd::va_t FirstBranch = 0x1000;
  const neverd::va_t SecondBranch = 0x1100;
  const neverd::va_t SharedTable = 0x2000;
  constexpr uint32_t SharedProofRank = 3;
  constexpr bool ConsumerAudit = true;
  const Key First = neverd::detail::makeI386GOTOFFProposalRootCacheKey(
      FirstBranch, SharedTable, SharedProofRank, ConsumerAudit);
  const Key Second = neverd::detail::makeI386GOTOFFProposalRootCacheKey(
      SecondBranch, SharedTable, SharedProofRank, ConsumerAudit);

  EXPECT_NE(First, Second)
      << "consumer-audit roots exclude the current candidate by address";

  const std::optional<std::set<neverd::va_t>> FirstRoots =
      std::set<neverd::va_t>{0x3100};
  const std::optional<std::set<neverd::va_t>> SecondRoots =
      std::set<neverd::va_t>{0x3000};
  for (bool ReverseOrder : {false, true}) {
    std::map<Key, std::optional<std::set<neverd::va_t>>> Cache;
    if (ReverseOrder) {
      Cache.emplace(Second, SecondRoots);
      Cache.emplace(First, FirstRoots);
    } else {
      Cache.emplace(First, FirstRoots);
      Cache.emplace(Second, SecondRoots);
    }
    EXPECT_EQ(Cache.size(), 2u);
    EXPECT_EQ(Cache.at(First), FirstRoots);
    EXPECT_EQ(Cache.at(Second), SecondRoots);
  }
}

TEST(JumpTableMaskClassification,
     ConstantOnlyScalarMaskRequiresTwoUnownedNonAddressConstants) {
  neverd::LowOp Mask;
  Mask.Opcode = neverd::NdOp::INT_AND;
  Mask.Output = neverd::NdVar::tmp(0x100, 4);
  Mask.addInput(neverd::NdVar::scalar(2, 4));
  Mask.addInput(neverd::NdVar::scalar(31, 4));
  ASSERT_TRUE(neverd::detail::isConstantOnlyScalarMask(Mask));

  auto ExpectRelevant = [&](neverd::NdVar Left, neverd::NdVar Right) {
    neverd::LowOp Candidate = Mask;
    Candidate.Inputs[0] = Left;
    Candidate.Inputs[1] = Right;
    EXPECT_FALSE(neverd::detail::isConstantOnlyScalarMask(Candidate));
  };

  ExpectRelevant(neverd::NdVar::dataAddress(2, 4, 0x1000), Mask.Inputs[1]);
  ExpectRelevant(Mask.Inputs[0], neverd::NdVar::codeAddress(31, 4, 0x2000));
  ExpectRelevant(neverd::NdVar::addressFragment(2, 4), Mask.Inputs[1]);
  ExpectRelevant(Mask.Inputs[0], neverd::NdVar::addressFragment(31, 4));

  neverd::NdVar OwnedLeft = Mask.Inputs[0];
  OwnedLeft.AddressOwnerVA = 0x3000;
  ExpectRelevant(OwnedLeft, Mask.Inputs[1]);
  neverd::NdVar OwnedRight = Mask.Inputs[1];
  OwnedRight.AddressOwnerVA = 0x4000;
  ExpectRelevant(Mask.Inputs[0], OwnedRight);

  ExpectRelevant(neverd::NdVar::reg(8, 4), Mask.Inputs[1]);
  ExpectRelevant(Mask.Inputs[0], neverd::NdVar::reg(12, 4));
}

TEST(JumpTableFixedPointTargetQueue, CanonicalizesRepeatedDiscoveryHistory) {
  std::vector<neverd::va_t> Targets{0x3000, 0x1000, 0x2000,
                                    0x1000, 0x3000, 0x2000};
  neverd::detail::canonicalizeFixedPointExplorationTargets(Targets);
  EXPECT_EQ(Targets, (std::vector<neverd::va_t>{0x1000, 0x2000, 0x3000}));

  Targets.insert(Targets.end(), {0x3000, 0x1000, 0x2000});
  neverd::detail::canonicalizeFixedPointExplorationTargets(Targets);
  EXPECT_EQ(Targets, (std::vector<neverd::va_t>{0x1000, 0x2000, 0x3000}))
      << "stable replay must not retain a second copy of the same edges";
}

TEST(TargetRoleProofContextKeyTest,
     DistinguishesModeOptionalPresenceAndRootContents) {
  const std::set<neverd::va_t> EmptyRoots;
  const neverd::detail::TargetRoleProofContextKey Baseline{
      /*ProofContextComplete=*/true,
      /*HasActiveProofRoots=*/false,
      /*ConsumerAuditMode=*/false,
      {}};

  EXPECT_TRUE(neverd::detail::targetRoleProofContextMatches(
      Baseline, /*ProofContextComplete=*/true,
      /*HasActiveProofRoots=*/false, /*ConsumerAuditMode=*/false, EmptyRoots));
  EXPECT_FALSE(neverd::detail::targetRoleProofContextMatches(
      Baseline, /*ProofContextComplete=*/false,
      /*HasActiveProofRoots=*/false, /*ConsumerAuditMode=*/false, EmptyRoots))
      << "an incomplete proof context must not reuse a complete proof";
  EXPECT_FALSE(neverd::detail::targetRoleProofContextMatches(
      Baseline, /*ProofContextComplete=*/true,
      /*HasActiveProofRoots=*/true, /*ConsumerAuditMode=*/false, EmptyRoots))
      << "a present empty override must not reuse an absent-root proof";
  EXPECT_FALSE(neverd::detail::targetRoleProofContextMatches(
      Baseline, /*ProofContextComplete=*/true,
      /*HasActiveProofRoots=*/false, /*ConsumerAuditMode=*/true, EmptyRoots))
      << "consumer-audit replay must not reuse a non-audit proof";

  const neverd::detail::TargetRoleProofContextKey Rooted{
      /*ProofContextComplete=*/true,
      /*HasActiveProofRoots=*/true,
      /*ConsumerAuditMode=*/true,
      {0x1000}};
  const std::set<neverd::va_t> DifferentRoots{0x2000};
  EXPECT_FALSE(neverd::detail::targetRoleProofContextMatches(
      Rooted, /*ProofContextComplete=*/true,
      /*HasActiveProofRoots=*/true, /*ConsumerAuditMode=*/true, DifferentRoots))
      << "equal-sized but different proof-root sets must not share a proof";
}

TEST_F(JTE_X86_32, AmbiguousI386GOTPCCarrySurvivesUnreplayedStableGraph) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_ambiguous_late_shape_loss");
  const neverd::Symbol *AmbiguousBranch =
      Image.findSymbol("jt_i386_gotoff_ambiguous_late_shape_loss_branch");
  const neverd::Symbol *ValidBranch =
      Image.findSymbol("jt_i386_gotoff_ambiguous_late_shape_loss_valid_branch");
  const neverd::Symbol *LateEdge =
      Image.findSymbol("jt_i386_gotoff_ambiguous_late_shape_loss_edge");
  const neverd::Symbol *ValidGOTPC = Image.findSymbol(
      "jt_i386_gotoff_ambiguous_late_shape_loss_valid_gotpc_field");
  const neverd::Symbol *ValidTable =
      Image.findSymbol("jt_i386_gotoff_late_valid_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(AmbiguousBranch, nullptr);
  ASSERT_NE(ValidBranch, nullptr);
  ASSERT_NE(LateEdge, nullptr);
  ASSERT_NE(ValidGOTPC, nullptr);
  ASSERT_NE(ValidTable, nullptr);
  ASSERT_EQ(ValidTable->Size, 8u);
  EXPECT_EQ(Image.I386GOTPCFields.count(ValidGOTPC->Addr), 1u)
      << "the sibling must use a supported single-writer call/pop GOTPC "
         "model";
  for (unsigned I = 0; I < 2; ++I) {
    const neverd::va_t Slot = ValidTable->Addr + I * 4;
    EXPECT_EQ(Image.CodePtrRelocSlots.count(Slot), 0u);
    EXPECT_EQ(Image.DataPtrRelocSlots.count(Slot), 0u);
    EXPECT_EQ(Image.RelCodeRelocSlots.count(Slot), 0u);
  }
  EXPECT_FALSE(LateEdge->IsFunc);
  EXPECT_EQ(Image.CodeRefTargets.count(LateEdge->Addr), 0u)
      << "raw table entries must not preseed the late predecessor as a CFG "
         "root";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_FALSE(Builder.proposalStageCommitTailEvidenceExhaustedForTesting())
      << "pending carry must come from an unreplayed stable query, not a "
         "resource rollback";

  auto HasOpcodeAt = [&](neverd::va_t Addr, neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  const bool LateEdgeDecoded = std::any_of(
      Low.Blocks.begin(), Low.Blocks.end(), [&](const neverd::LowBlock &Block) {
        return std::any_of(
            Block.Ops.begin(), Block.Ops.end(),
            [&](const neverd::LowOp &Op) { return Op.Addr == LateEdge->Addr; });
      });
  EXPECT_TRUE(LateEdgeDecoded)
      << "the independently published table must decode the late predecessor";
  EXPECT_TRUE(Builder.hasPendingI386GOTPCAmbiguityForTesting())
      << "the stable graph lost the structural slice before reaching the exact "
         "negative-replay seam";
  EXPECT_TRUE(HasOpcodeAt(AmbiguousBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(AmbiguousBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(AmbiguousBranch->Addr), 1u);
  EXPECT_EQ(
      Low.EverPublishedJumpTableBranchAddresses.count(AmbiguousBranch->Addr),
      0u);

  const auto Valid = std::find_if(
      Low.JumpTables.begin(), Low.JumpTables.end(),
      [&](const auto &Table) { return Table.InsnAddr == ValidBranch->Addr; });
  ASSERT_NE(Valid, Low.JumpTables.end());
  EXPECT_EQ(Valid->Targets.size(), 2u);
  EXPECT_TRUE(HasOpcodeAt(ValidBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(ValidBranch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(ValidBranch->Addr), 0u);
}

TEST_F(JTE_X86_32, AmbiguousI386GOTPCReplaySurvivesCommitTailExhaustion) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict");
  const neverd::Symbol *AmbiguousBranch =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_ambiguous_branch");
  const neverd::Symbol *CallbackBranch =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_callback_branch");
  const neverd::Symbol *ValidBranch =
      Image.findSymbol("jt_i386_gotoff_same_field_conflict_valid_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(AmbiguousBranch, nullptr);
  ASSERT_NE(CallbackBranch, nullptr);
  ASSERT_NE(ValidBranch, nullptr);

  struct BudgetedBuild {
    neverd::LowFunc Low;
    bool CommitTailExhausted = false;
    bool RollbackRetainedPending = false;
    bool PendingCarry = false;
  };
  auto BuildWithBudget = [&](size_t Budget,
                             bool ExhaustStableCommitTail = false) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::X86));
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    Builder.setExhaustStableI386AmbiguityCommitTailForTesting(
        ExhaustStableCommitTail);
    BudgetedBuild Result;
    Result.Low = Builder.build(Image, Decoder, Function->Addr, Function->Name);
    Result.CommitTailExhausted =
        Builder.proposalStageCommitTailEvidenceExhaustedForTesting();
    Result.RollbackRetainedPending =
        Builder.commitTailRollbackRetainedPendingI386AmbiguityForTesting();
    Result.PendingCarry = Builder.hasPendingI386GOTPCAmbiguityForTesting();
    return Result;
  };
  auto HasOpcodeAt = [](const neverd::LowFunc &Low, neverd::va_t Addr,
                        neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  auto IsComplete = [&](const BudgetedBuild &Result) {
    const auto Valid = std::find_if(
        Result.Low.JumpTables.begin(), Result.Low.JumpTables.end(),
        [&](const auto &Table) { return Table.InsnAddr == ValidBranch->Addr; });
    return Valid != Result.Low.JumpTables.end() && Valid->Targets.size() == 2 &&
           HasOpcodeAt(Result.Low, AmbiguousBranch->Addr,
                       neverd::NdOp::INDIR_BR) &&
           HasOpcodeAt(Result.Low, CallbackBranch->Addr,
                       neverd::NdOp::INDIR_CALL);
  };

  const size_t CompleteBudget =
      neverd::limits::kMaxJumpTableMaskFixedPointEvidenceWork;
  ASSERT_TRUE(IsComplete(BuildWithBudget(CompleteBudget)));

  // Trigger the exact stable-stage transaction boundary directly.  Searching
  // for "first complete minus one" is brittle because stricter candidate
  // accounting can legitimately move an earlier proof boundary without
  // changing the atomic commit tail itself.
  const BudgetedBuild Boundary =
      BuildWithBudget(CompleteBudget, /*ExhaustStableCommitTail=*/true);
  EXPECT_TRUE(Boundary.CommitTailExhausted)
      << "the one-shot hook must fail at the atomically prepaid stable commit "
         "tail";
  EXPECT_TRUE(Boundary.RollbackRetainedPending)
      << "the injected commit-tail rollback must retain the exact pending key "
         "before the next immutable graph retries";
  EXPECT_FALSE(Boundary.PendingCarry)
      << "the next stable graph must replay and retire the retained key";
  EXPECT_TRUE(IsComplete(Boundary));
  EXPECT_TRUE(
      HasOpcodeAt(Boundary.Low, AmbiguousBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(Boundary.Low, AmbiguousBranch->Addr,
                           neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(
      Boundary.Low.UnsafeIndirectBranchAddresses.count(AmbiguousBranch->Addr),
      1u);
  EXPECT_EQ(Boundary.Low.EverPublishedJumpTableBranchAddresses.count(
                AmbiguousBranch->Addr),
            0u);
  EXPECT_TRUE(HasOpcodeAt(Boundary.Low, CallbackBranch->Addr,
                          neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(
      HasOpcodeAt(Boundary.Low, CallbackBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_EQ(
      Boundary.Low.UnsafeIndirectBranchAddresses.count(CallbackBranch->Addr),
      0u);
  EXPECT_TRUE(
      HasOpcodeAt(Boundary.Low, ValidBranch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(
      HasOpcodeAt(Boundary.Low, ValidBranch->Addr, neverd::NdOp::INDIR_CALL));
  const auto BoundaryValid = std::find_if(
      Boundary.Low.JumpTables.begin(), Boundary.Low.JumpTables.end(),
      [&](const auto &Table) { return Table.InsnAddr == ValidBranch->Addr; });
  ASSERT_NE(BoundaryValid, Boundary.Low.JumpTables.end());
  EXPECT_EQ(BoundaryValid->Targets.size(), 2u);
  EXPECT_EQ(Boundary.Low.UnsafeIndirectBranchAddresses.count(ValidBranch->Addr),
            0u);

  const BudgetedBuild Complete = BuildWithBudget(CompleteBudget);
  EXPECT_TRUE(IsComplete(Complete));
  EXPECT_FALSE(Complete.CommitTailExhausted);
  EXPECT_FALSE(Complete.PendingCarry)
      << "a stable exact replay must retire the matching pending query key";
  EXPECT_EQ(
      Complete.Low.UnsafeIndirectBranchAddresses.count(AmbiguousBranch->Addr),
      1u);
  EXPECT_EQ(
      Complete.Low.UnsafeIndirectBranchAddresses.count(CallbackBranch->Addr),
      0u);
  EXPECT_EQ(Complete.Low.UnsafeIndirectBranchAddresses.count(ValidBranch->Addr),
            0u);
}

TEST_F(JTE_X86_32, GOTPCOperandBindingRejectsDisplacementImmediateCollision) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotpc_operand_collision");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr,
                                            "jt_i386_gotpc_operand_collision");

  ASSERT_EQ(Low.I386GetPcOccurrences.size(), 1u);
  EXPECT_TRUE(Low.RelocatedInstructionScalarModelOccurrences.empty())
      << "the GOTPC immediate must not authenticate a numerically equal "
         "effective-address displacement in the same instruction";
}

TEST_F(JTE_X86_32, AbsoluteDataRelocationCannotMasqueradeAsGOTOFF) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_abs32_displacement_switch");
  const neverd::Symbol *Table = Image.findSymbol("jt_i386_abs32_switch_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);

  std::vector<neverd::RelocatedAddressField> Fields;
  for (const auto &[FieldVA, Field] : Image.DataAddressRelocOperands)
    if (FieldVA >= Function->Addr &&
        FieldVA < Function->Addr + Function->Size &&
        Field.TargetVA == Table->Addr)
      Fields.push_back(Field);
  ASSERT_EQ(Fields.size(), 1u);
  EXPECT_EQ(Fields.front().Kind, neverd::RelocatedAddressFieldKind::Generic);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(
      Image, Decoder, Function->Addr, "jt_i386_abs32_displacement_switch");
  ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  EXPECT_TRUE(Low.JumpTables.empty())
      << "R_386_32 is an absolute address field, not a GOTOFF displacement";
}

TEST_F(JTE_X86_32, GOTOFFSwitchRequiresTheExactScalarModelOrigin) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  auto Recover = [&](llvm::StringRef Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr);
    if (!Function)
      return neverd::LowFunc{};
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::X86));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Computed = Recover("jt_i386_gotoff_literal_zero_base");
  ASSERT_EQ(Computed.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  EXPECT_TRUE(Computed.JumpTables.empty())
      << "an independently computed zero cannot borrow another register's "
         "GOT model occurrence";

  const neverd::LowFunc Mixed = Recover("jt_i386_gotoff_mixed_zero_base");
  ASSERT_EQ(Mixed.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  EXPECT_TRUE(Mixed.JumpTables.empty())
      << "a merge containing an unauthenticated zero arm is not a must-origin "
         "GOT base";
}

TEST_F(JTE_X86_32, PreScaledGOTOFFRequiresExactFieldAndModelZeroOrigin) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  auto Recover = [&](llvm::StringRef Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr);
    if (!Function)
      return neverd::LowFunc{};
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::X86));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Authenticated =
      Recover("jt_i386_gotoff_prescaled_call_pop");
  ASSERT_EQ(Authenticated.JumpTables.size(), 1u);
  EXPECT_EQ(Authenticated.JumpTables.front().Targets.size(), 4u);

  const neverd::LowFunc Absolute = Recover("jt_i386_abs32_prescaled_switch");
  ASSERT_EQ(Absolute.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  EXPECT_TRUE(Absolute.JumpTables.empty())
      << "a pre-scaled R_386_32 operand must not borrow GOTOFF semantics";

  const neverd::LowFunc Literal =
      Recover("jt_i386_gotoff_prescaled_literal_zero");
  ASSERT_EQ(Literal.RelocatedInstructionScalarModelOccurrences.size(), 1u);
  EXPECT_TRUE(Literal.JumpTables.empty())
      << "an exact pre-scaled GOTOFF field still requires the exact base input "
         "to reach the model-zero occurrence";
}

// A completed proposal stage rejects the second dispatch, whose %ebx one path
// replaced, and the branch becomes a tail call.  A stage that runs out of
// evidence after the first dispatch never reaches the second.  The second
// was claimed as a GOTOFF table shape before, so it stays an opaque, unsafe
// branch, as a candidate whose own proof ran out does.
TEST_F(JTE_X86_32, StageAbortKeepsAnUnreachedTableShapeOpaque) {
  auto ImageOrErr = neverd::loadBinary(i386GOTOFFStageAbortObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_stage_pair");
  const neverd::Symbol *First =
      Image.findSymbol("jt_i386_gotoff_stage_pair_first");
  const neverd::Symbol *Second =
      Image.findSymbol("jt_i386_gotoff_stage_pair_second");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);

  auto Build = [&](bool AbortAfterFirst) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::X86));
    neverd::CFGBuilder Builder;
    if (AbortAfterFirst)
      Builder.setExhaustProposalStageAfterCandidateForTesting(First->Addr);
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };
  auto HasOpcodeAt = [&](const neverd::LowFunc &Low, neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Second->Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };

  // A completed stage rejects the second dispatch as a table.  Its jump
  // reads labels of its own function all the same and is no call through
  // them.
  const neverd::LowFunc Completed = Build(/*AbortAfterFirst=*/false);
  EXPECT_TRUE(HasOpcodeAt(Completed, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(Completed, neverd::NdOp::INDIR_CALL));

  const neverd::LowFunc Aborted = Build(/*AbortAfterFirst=*/true);
  EXPECT_TRUE(HasOpcodeAt(Aborted, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(Aborted, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Aborted.UnsafeIndirectBranchAddresses.count(Second->Addr), 1u);
}

// GCC reaches the GOT through a call to a get-PC thunk rather than call/pop.
// The call is lifted as a copy of its return address, which seeds the GOTPC
// model as the pop does.  Before, neither switch had a model, so both printed
// as a call through the table entry.
TEST_F(JTE_X86_32, GetPcThunkCallSeedsTheGOTModel) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCThunkObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  for (const auto &[Name, Cases] :
       {std::pair<std::string, unsigned>{"jt_i386_thunk_switch", 5},
        {"jt_i386_thunk_fused_switch", 4}}) {
    SCOPED_TRACE(Name);
    const neverd::Symbol *Function = Image.findSymbol(Name);
    const neverd::Symbol *Branch = Image.findSymbol(Name + "_branch");
    ASSERT_NE(Function, nullptr);
    ASSERT_NE(Branch, nullptr);
    std::vector<neverd::va_t> Labels;
    for (unsigned Case = 0; Case != Cases; ++Case) {
      const neverd::Symbol *Label =
          Image.findSymbol(Name + "_case" + std::to_string(Case));
      ASSERT_NE(Label, nullptr);
      Labels.push_back(Label->Addr);
    }

    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_EQ(Low.JumpTables.front().InsnAddr, Branch->Addr);
    EXPECT_EQ(Low.JumpTables.front().Targets, Labels);
  }
}

// The thunk loads %ebx, so its return address seeds only %ebx.  A GOTPC add
// to %eax at the same address does not compute the GOT.
TEST_F(JTE_X86_32, GetPcThunkSeedsOnlyTheRegisterItLoads) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCThunkObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_thunk_other_register");
  const neverd::Symbol *Branch =
      Image.findSymbol("jt_i386_thunk_other_register_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Branch, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.RelocatedInstructionScalarModelOccurrences.empty());
  for (const auto &Table : Low.JumpTables)
    EXPECT_NE(Table.InsnAddr, Branch->Addr);
}

TEST_F(JTE_X86_32, GOTPCModelBudgetExhaustionPublishesNoPartialProof) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_switch_call_pop");
  const neverd::Symbol *Branch =
      Image.findSymbol("jt_i386_gotoff_switch_call_pop_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Branch, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  Builder.setI386GOTModelEvidenceBudgetForTesting(0);
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr,
                                            "jt_i386_gotoff_switch_call_pop");

  EXPECT_TRUE(Low.RelocatedInstructionScalarModelOccurrences.empty());
  EXPECT_TRUE(Low.JumpTables.empty())
      << "budget exhaustion must not publish a partial GOT model batch";
  auto HasOpcodeAt = [&](neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Branch->Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  EXPECT_TRUE(HasOpcodeAt(neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(Branch->Addr), 1u);
  EXPECT_EQ(Low.EverPublishedJumpTableBranchAddresses.count(Branch->Addr), 0u);
}

TEST_F(JTE_X86_32, GOTPCModelGraphWorkExhaustionFailsClosed) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_switch_call_pop");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X86));
  neverd::CFGBuilder Builder;
  // Model collection consumes fewer than 64 units, leaving a non-zero balance
  // for the whole-CFG query.  The query itself must consume that same balance
  // and report incomplete rather than caching a false model-origin fact.
  Builder.setI386GOTModelEvidenceBudgetForTesting(64);
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr,
                                            "jt_i386_gotoff_switch_call_pop");

  EXPECT_TRUE(Low.RelocatedInstructionScalarModelOccurrences.empty());
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_32, GOTOFFProposalBudgetExhaustionFailsClosed) {
  auto ImageOrErr = neverd::loadBinary(i386GOTPCModelObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_i386_gotoff_switch_call_pop");
  const neverd::Symbol *Branch =
      Image.findSymbol("jt_i386_gotoff_switch_call_pop_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Branch, nullptr);

  struct BudgetedBuild {
    neverd::LowFunc Low;
    bool GraphQueryIssued = false;
    bool GraphBudgetExhausted = false;
  };
  auto BuildWithBudget = [&](size_t Budget) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::X86));
    neverd::CFGBuilder Builder;
    Builder.setI386GOTOFFProposalEvidenceBudgetForTesting(Budget);
    BudgetedBuild Result;
    Result.Low = Builder.build(Image, Decoder, Function->Addr,
                               "jt_i386_gotoff_switch_call_pop");
    Result.GraphQueryIssued = Builder.i386GOTOFFGraphQueryIssuedForTesting();
    Result.GraphBudgetExhausted =
        Builder.i386GOTOFFGraphQueryBudgetExhaustedForTesting();
    return Result;
  };
  auto ExpectOpaque = [&](const BudgetedBuild &Result, size_t Budget) {
    SCOPED_TRACE(Budget);
    const neverd::LowFunc &Low = Result.Low;

    ASSERT_EQ(Low.RelocatedInstructionScalarModelOccurrences.size(), 1u)
        << "model completion has an independent transactional budget";
    EXPECT_TRUE(Low.JumpTables.empty())
        << "proposal-budget exhaustion must not suppress relocation roots or "
           "publish a partial GOTOFF table proof";
    auto HasOpcodeAt = [&](neverd::NdOp Opcode) {
      for (const neverd::LowBlock &Block : Low.Blocks)
        for (const neverd::LowOp &Op : Block.Ops)
          if (Op.Addr == Branch->Addr && Op.Opcode == Opcode)
            return true;
      return false;
    };
    EXPECT_TRUE(HasOpcodeAt(neverd::NdOp::INDIR_BR));
    EXPECT_FALSE(HasOpcodeAt(neverd::NdOp::INDIR_CALL));
    EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(Branch->Addr), 1u)
        << "an unfinished exact GOTOFF proof is opaque, not callback evidence";
    EXPECT_EQ(Low.EverPublishedJumpTableBranchAddresses.count(Branch->Addr),
              0u);
  };
  // Budget zero stops before the combined reaching-value query.
  const BudgetedBuild Zero = BuildWithBudget(0);
  EXPECT_FALSE(Zero.GraphQueryIssued);
  ExpectOpaque(Zero, 0);

  // This allowance reaches the combined query with margin after all
  // root/model bookkeeping and the paired-consumer occurrence inventory,
  // then exhausts only inside metered graph propagation.  Passing a null
  // GraphWorkBudget makes that query unbounded
  // and incorrectly publishes the table (with EverPublished set and no unsafe
  // identity), so the semantic assertions below are a true wiring mutation.
  constexpr size_t QueryBudget = 6000;
  const BudgetedBuild GraphBoundary = BuildWithBudget(QueryBudget);
  EXPECT_TRUE(GraphBoundary.GraphQueryIssued);
  EXPECT_TRUE(GraphBoundary.GraphBudgetExhausted)
      << "the selected bounded combined query must consume its graph "
         "allowance; budget="
      << QueryBudget;
  ExpectOpaque(GraphBoundary, QueryBudget);
}

TEST_F(JTE_X86_32, FullWidthESPPrivateFrameSpillPreservesSwitch) {
  auto R = liftToLLVMIRUnopt(frameLaneX86Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "jt_i386_private_frame_spill");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("switch i"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 0, label"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 1, label"), std::string::npos) << Body;
  // A recovered switch deliberately traps on selectors outside its proven
  // domain.  The regression is the absence of the two-case switch (the whole
  // indirect branch becoming an unsafe trap), not that sound default block.
  EXPECT_NE(Body.find("jt.default.trap"), std::string::npos) << Body;
  EXPECT_NE(Body.find("\"neverd.control-flow.failure\"(i32 2, i64 "),
            std::string::npos)
      << Body;
}

//===----------------------------------------------------------------------===//
// x86-64
//===----------------------------------------------------------------------===//

class JTE_X86_64 : public NeverDLiftTest {
protected:
  void expectMutableTableFailsClosed(const fs::path &Object,
                                     const std::string &Function);
};

static fs::path jteX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_enhanced.o";
}

static fs::path recursiveSwitchX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_recursive.o";
}

static fs::path rbpTableBaseX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_rbp_base.o";
}

// `rbp_dispatch` loads RBP with the table address before the read. A frame
// register that holds a constant there is no frame base, so the stack-table
// probe never runs: even with no stack-table budget, the table is the plain
// relative table whose offsets start .rodata.
TEST_F(JTE_X86_64, RBPLoadedWithATableAddressIsNoFrameBase) {
  auto ImageOrErr = neverd::loadBinary(rbpTableBaseX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("rbp_dispatch");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < 6; ++Case) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Case * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }

  for (size_t Budget :
       {size_t{0}, size_t{neverd::limits::kMaxJumpTableStackEvidenceWork}}) {
    SCOPED_TRACE(Budget);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    Builder.setStackTableEvidenceBudgetForTesting(Budget);
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_EQ(Low.JumpTables.front().BaseAddr, Rodata->VA);
    EXPECT_EQ(Low.JumpTables.front().Targets, Expected);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  }
}

static fs::path frameTailJumpX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_frame_tail_jump.o";
}

// A register jump that runs once its block has released the frame every path
// into it allocated leaves the function, as a tail call does, so it does not
// withdraw the function's relative table; one that runs inside the frame
// still does.
TEST_F(JTE_X86_64, JumpsAfterReleasingTheFrameKeepTheRelativeTable) {
  auto ImageOrErr = neverd::loadBinary(frameTailJumpX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  const auto TableAt = [&](neverd::va_t Base) {
    std::vector<neverd::va_t> Targets;
    for (size_t Case = 0; Case < 4; ++Case) {
      const uint8_t *Bytes = Image.readVA(Base + Case * 4, 4);
      EXPECT_NE(Bytes, nullptr);
      int32_t Entry = 0;
      if (Bytes)
        std::memcpy(&Entry, Bytes, sizeof(Entry));
      Targets.push_back(Base + static_cast<int64_t>(Entry));
    }
    return Targets;
  };
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr);
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function ? Function->Addr : 0, Name);
  };

  const neverd::LowFunc Tail = Build("tail_dispatch");
  ASSERT_EQ(Tail.JumpTables.size(), 1u);
  EXPECT_EQ(Tail.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Tail.JumpTables.front().Targets, TableAt(Rodata->VA));

  const neverd::LowFunc Framed = Build("framed_dispatch");
  EXPECT_TRUE(Framed.JumpTables.empty());
}

static fs::path slotReloadGuardX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_slot_reload_guard.o";
}

// A switch byte kept in a frame slot after a call: the guard compares the
// slot and the dispatch reloads it.  Two loads of the slot with no store and
// no call between them read one value, so the guard bounds the table; a call
// between them leaves the reload unbounded.
TEST_F(JTE_X86_64, AReloadOfTheComparedSlotIsTheGuardedIndex) {
  auto ImageOrErr = neverd::loadBinary(slotReloadGuardX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr);
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function ? Function->Addr : 0, Name);
  };

  const neverd::LowFunc Reload = Build("slot_dispatch");
  ASSERT_EQ(Reload.JumpTables.size(), 1u);
  const neverd::va_t Base = Reload.JumpTables.front().BaseAddr;
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < 4; ++Case) {
    const uint8_t *Bytes = Image.readVA(Base + Case * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Base + static_cast<int64_t>(Entry));
  }
  EXPECT_EQ(Reload.JumpTables.front().Targets, Expected);

  const neverd::LowFunc AfterCall = Build("slot_dispatch_after_call");
  EXPECT_TRUE(AfterCall.JumpTables.empty());
}

static fs::path tailStubX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_tail_stub.o";
}

// `cleanup_dispatch` jumps past its end, where padding falls into `helper`,
// and it also calls `helper`. The graph models the edge into `helper` as a
// tail call at helper's entry; that record holds none of this function's
// code, so the call does not enter this function and its table stays.
TEST_F(JTE_X86_64, CallsToATailCalledEntryKeepTheRelativeTable) {
  auto ImageOrErr = neverd::loadBinary(tailStubX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("cleanup_dispatch");
  ASSERT_NE(Function, nullptr);
  const neverd::Symbol *Helper = Image.findSymbol("helper");
  ASSERT_NE(Helper, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < 6; ++Case) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Case * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const std::set<neverd::va_t> FunctionEntries{Function->Addr, Helper->Addr};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Low.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

static fs::path byteSwitchX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_byte_switch.o";
}

static fs::path maskedByteX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_masked_byte.o";
}

static fs::path guardChainX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_guard_chain.o";
}

// `tag_name` compares the 80 sparse cases of its first switch one by one.
// Its second switch dispatches through an 8-entry table that every one of
// those compares controls. That guard batch outgrows the ordinary allowance,
// and its value queries cross more blocks than the expanded depth; the table
// still gets the bound of its own `ja` guard.
TEST_F(JTE_X86_64, TableBehindALongCompareChainKeepsItsBound) {
  auto ImageOrErr = neverd::loadBinary(guardChainX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("tag_name");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < 8; ++Case) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Case * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Low.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

static fs::path cyclicSadX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_cyclic_sad.o";
}

// Both cyclic switches mask a sum of absolute differences with `and $7`. The
// cases rewrite the arrays the next round sums, so the search for masks
// upstream of the AND cannot finish once the cases are reachable. Every slot
// the mask names in `jt_cyclic_sad8` is one of its own eight relocated slots,
// so the mask's coordinates stand. `jt_cyclic_sad_short` owns four relocated
// slots under the same mask; its dispatch stays unresolved.
TEST_F(JTE_X86_64, CyclicMaskedSelectorReadsOnlyItsOwnRelocatedSlots) {
  auto ImageOrErr = neverd::loadBinary(cyclicSadX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const neverd::Symbol &Function) {
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function.Addr, Function.Name);
  };

  const neverd::Symbol *Function = Image.findSymbol("jt_cyclic_sad8");
  const neverd::Symbol *Table = Image.findSymbol("jt_cyclic_sad8_table");
  const neverd::Symbol *Branch = Image.findSymbol("jt_cyclic_sad8_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_NE(Branch, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < 8; ++Case) {
    const uint8_t *Bytes = Image.readVA(Table->Addr + Case * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Table->Addr + static_cast<int64_t>(Entry));
  }
  const neverd::LowFunc Low = Build(*Function);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().InsnAddr, Branch->Addr);
  EXPECT_EQ(Low.JumpTables.front().BaseAddr, Table->Addr);
  EXPECT_EQ(Low.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());

  const neverd::Symbol *Short = Image.findSymbol("jt_cyclic_sad_short");
  const neverd::Symbol *ShortBranch =
      Image.findSymbol("jt_cyclic_sad_short_branch");
  ASSERT_NE(Short, nullptr);
  ASSERT_NE(ShortBranch, nullptr);
  const neverd::LowFunc Refused = Build(*Short);
  for (const neverd::JumpTable &Candidate : Refused.JumpTables)
    if (Candidate.InsnAddr == ShortBranch->Addr)
      EXPECT_TRUE(Candidate.AnalysisOnly);
  EXPECT_TRUE(Refused.UnsafeIndirectBranchAddresses.count(ShortBranch->Addr));
}

static fs::path twoMachinesX64Obj(const char *Name) {
  return fs::path(TEST_OBJ_DIR) / Name;
}

// Two state machines whose adjacent relative tables form one relocation run.
// The second machine's entry dispatch is reachable only through the first
// machine's table edges, and the first machine's entry dispatch closes only
// once the second machine is resolved.  Each dispatch still reads only its own
// table: a loop dispatch all five slots, an entry dispatch slot 0.  Seeded
// with the first machine's exit state instead, the second entry dispatch reads
// the word before its table, and no table may decode a foreign slot.
TEST_F(JTE_X86_64, TwoStateMachinesReadOnlyTheirOwnAdjacentTables) {
  struct Lifted {
    std::map<neverd::va_t, std::vector<neverd::va_t>> Tables;
    neverd::LowFunc Low;
  };
  const auto Lift = [&](const char *Object, const char *Name,
                        size_t Budget = 0) -> std::optional<Lifted> {
    auto ImageOrErr = neverd::loadBinary(twoMachinesX64Obj(Object));
    if (!ImageOrErr) {
      ADD_FAILURE() << llvm::toString(ImageOrErr.takeError());
      return std::nullopt;
    }
    neverd::BinaryImage &Image = *ImageOrErr;
    Lifted Result;
    // The five targets each table's relative words name.
    for (const neverd::Section &Section : Image.Sections) {
      if (Section.Name != ".rodata")
        continue;
      for (neverd::va_t Base : {Section.VA, Section.VA + 20}) {
        for (size_t Slot = 0; Slot < 5; ++Slot) {
          const uint8_t *Bytes = Image.readVA(Base + Slot * 4, 4);
          if (!Bytes)
            return std::nullopt;
          int32_t Entry = 0;
          std::memcpy(&Entry, Bytes, sizeof(Entry));
          Result.Tables[Base].push_back(Base + static_cast<int64_t>(Entry));
        }
      }
    }
    const neverd::Symbol *Function = Image.findSymbol(Name);
    neverd::Decoder Decoder;
    if (!Function || !Decoder.init(Image.Arch, Image.Mode))
      return std::nullopt;
    neverd::CFGBuilder Builder;
    if (Budget != 0)
      Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    Result.Low = Builder.build(Image, Decoder, Function->Addr, Function->Name);
    return Result;
  };

  const auto Machines =
      Lift("test_jumptable_two_machines.o", "jt_two_machines");
  ASSERT_TRUE(Machines);
  ASSERT_EQ(Machines->Tables.size(), 2u);
  const neverd::LowFunc &Low = Machines->Low;
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  ASSERT_EQ(Low.JumpTables.size(), 4u);
  std::map<neverd::va_t, std::vector<std::vector<neverd::va_t>>> ByBase;
  for (const neverd::JumpTable &Table : Low.JumpTables) {
    EXPECT_FALSE(Table.AnalysisOnly);
    ASSERT_TRUE(Table.HasBaseAddr);
    ByBase[Table.BaseAddr].push_back(Table.Targets);
  }
  ASSERT_EQ(ByBase.size(), 2u);
  for (const auto &[Base, Targets] : Machines->Tables) {
    ASSERT_EQ(ByBase.count(Base), 1u);
    std::vector<std::vector<neverd::va_t>> Read = ByBase.at(Base);
    std::sort(Read.begin(), Read.end(),
              [](const auto &L, const auto &R) { return L.size() < R.size(); });
    ASSERT_EQ(Read.size(), 2u);
    EXPECT_EQ(Read[0], std::vector<neverd::va_t>{Targets.front()});
    EXPECT_EQ(Read[1], Targets);
  }

  // An exhausted proof account publishes nothing and keeps the dispatch.
  const auto Starved = Lift("test_jumptable_two_machines.o", "jt_two_machines",
                            /*Budget=*/1);
  ASSERT_TRUE(Starved);
  EXPECT_TRUE(std::all_of(
      Starved->Low.JumpTables.begin(), Starved->Low.JumpTables.end(),
      [](const neverd::JumpTable &Table) { return Table.AnalysisOnly; }));
  EXPECT_FALSE(Starved->Low.UnsafeIndirectBranchAddresses.empty());

  const auto Escaped =
      Lift("test_jumptable_two_machines_escape.o", "jt_two_machines_escape");
  ASSERT_TRUE(Escaped);
  ASSERT_EQ(Escaped->Tables.size(), 2u);
  EXPECT_FALSE(Escaped->Low.UnsafeIndirectBranchAddresses.empty());
  for (const neverd::JumpTable &Table : Escaped->Low.JumpTables) {
    if (Table.AnalysisOnly)
      continue;
    ASSERT_EQ(Escaped->Tables.count(Table.BaseAddr), 1u);
    const std::vector<neverd::va_t> &Targets =
        Escaped->Tables.at(Table.BaseAddr);
    for (neverd::va_t Target : Table.Targets)
      EXPECT_NE(std::find(Targets.begin(), Targets.end(), Target),
                Targets.end());
  }
}

// The first entry dispatch can never close: one of its cases dispatches
// through the same table with an index loaded from memory.  The second machine
// is entered only through that entry dispatch's provisional edge, so its
// constant entry dispatch may read the overlay, but the first entry dispatch
// stays unproved, and with it every table: each of the three jumps goes by
// value to the labels its table names, and nowhere else.
TEST_F(JTE_X86_64, SecondMachineBehindAnOpenEntryDispatchProvesNoTable) {
  auto ImageOrErr =
      neverd::loadBinary(twoMachinesX64Obj("test_jumptable_open_donor.o"));
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("jt_open_donor");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  std::map<int, const neverd::LowBlock *> ById;
  const neverd::LowBlock *EntryBlock = nullptr;
  for (const neverd::LowBlock &Block : Low.Blocks) {
    ById[Block.Id] = &Block;
    if (Block.StartAddr == Function->Addr)
      EntryBlock = &Block;
  }
  ASSERT_NE(EntryBlock, nullptr);
  neverd::va_t EntryDispatch = 0;
  for (const neverd::LowOp &Op : EntryBlock->Ops)
    if (Op.Opcode == neverd::NdOp::INDIR_BR)
      EntryDispatch = Op.Addr;
  ASSERT_NE(EntryDispatch, 0u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.count(EntryDispatch));
  for (const neverd::JumpTable &Table : Low.JumpTables)
    EXPECT_TRUE(Table.AnalysisOnly);

  std::map<neverd::va_t, std::set<neverd::va_t>> LabelsOf;
  for (const neverd::JumpTable &Dispatch : Low.ValueDispatches) {
    EXPECT_TRUE(Dispatch.ValueDispatch);
    EXPECT_EQ(Dispatch.Targets.size(), 5u);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.count(Dispatch.InsnAddr));
    LabelsOf[Dispatch.InsnAddr] = {Dispatch.Targets.begin(),
                                   Dispatch.Targets.end()};
  }
  EXPECT_EQ(LabelsOf.size(), 3u);
  std::set<int> Reached{EntryBlock->Id};
  std::vector<int> Work{EntryBlock->Id};
  std::set<neverd::va_t> Dispatched;
  while (!Work.empty()) {
    const auto It = ById.find(Work.back());
    Work.pop_back();
    ASSERT_NE(It, ById.end());
    const neverd::LowBlock &Block = *It->second;
    const bool Jumps =
        !Block.Ops.empty() && Block.Ops.back().Opcode == neverd::NdOp::INDIR_BR;
    std::set<neverd::va_t> Entered;
    for (int Succ : Block.Succs) {
      ASSERT_EQ(ById.count(Succ), 1u);
      Entered.insert(ById.at(Succ)->StartAddr);
      if (Reached.insert(Succ).second)
        Work.push_back(Succ);
    }
    if (!Jumps)
      continue;
    const neverd::va_t Jump = Block.Ops.back().Addr;
    Dispatched.insert(Jump);
    EXPECT_EQ(Entered, LabelsOf[Jump]) << Jump;
  }
  EXPECT_EQ(Dispatched.size(), 3u);
}

static fs::path narrowGuardX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard.o";
}

// `cmpb $0x81, %dl; ja` bounds a byte lane past its sign bit (GCC's shape for
// sqlite3VdbeExec).  Indexed by that lane zero-extended, the dispatch reads
// all 130 slots.  Sign-extended after the compare, sign-extended into the
// compared register before it, or sign-extended to 32 bits before the
// implicit zero-extend, lane values 0x80 and 0x81 are no slots, so those
// dispatches stay unresolved.  A byte copied into the index's low lane leaves
// the caller's upper bits in the index, so even a 128-slot bound does not
// bound it.
TEST_F(JTE_X86_64, NarrowGuardPastTheSignBitBoundsOnlyAZeroExtendedIndex) {
  auto ImageOrErr = neverd::loadBinary(narrowGuardX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 130; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Zext = Build("jt_narrow_zext");
  ASSERT_EQ(Zext.JumpTables.size(), 1u);
  EXPECT_FALSE(Zext.JumpTables.front().AnalysisOnly);
  EXPECT_EQ(Zext.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Zext.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Zext.UnsafeIndirectBranchAddresses.empty());

  for (const char *Name : {"jt_narrow_sext", "jt_narrow_sext_before",
                           "jt_narrow_sextl", "jt_copied_lane"}) {
    SCOPED_TRACE(Name);
    const neverd::LowFunc Refused = Build(Name);
    EXPECT_FALSE(Refused.UnsafeIndirectBranchAddresses.empty());
    for (const neverd::JumpTable &Table : Refused.JumpTables)
      EXPECT_TRUE(Table.AnalysisOnly);
  }
}

static fs::path narrowLoadX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_load.o";
}

// `cmpb $0x81, %al; ja` bounds the low lane of the register the byte was
// loaded into, which is also the table index (pcre2's set_start_bits).  A
// `movzbl` lane binds through the extended lane's identity and a `movzbq`
// lane through the lane source's, and each dispatch reads all 130 slots.
// After `movsbl; cltq` and `movsbq` those identities hold only with sign
// extension, and after a bare `movsbl` not at all, so those dispatches stay
// unresolved.
TEST_F(JTE_X86_64, LoadedByteLanePastTheSignBitBoundsAZeroExtendedIndex) {
  auto ImageOrErr = neverd::loadBinary(narrowLoadX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  // Each table holds 130 entries and a zero word.
  const auto TableBase = [&](size_t Table) {
    return Rodata->VA + Table * 131 * 4;
  };
  const auto Entries = [&](size_t Table) {
    std::vector<neverd::va_t> Targets;
    for (size_t Slot = 0; Slot < 130; ++Slot) {
      const uint8_t *Bytes = Image.readVA(TableBase(Table) + Slot * 4, 4);
      if (!Bytes)
        return std::vector<neverd::va_t>{};
      int32_t Entry = 0;
      std::memcpy(&Entry, Bytes, sizeof(Entry));
      Targets.push_back(TableBase(Table) + static_cast<int64_t>(Entry));
    }
    return Targets;
  };
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  for (const auto &[Name, Table] : {std::pair{"jt_load_movzbl", size_t{0}},
                                    std::pair{"jt_load_movzbq", size_t{1}}}) {
    SCOPED_TRACE(Name);
    const std::vector<neverd::va_t> Expected = Entries(Table);
    ASSERT_EQ(Expected.size(), 130u);
    const neverd::LowFunc Low = Build(Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_FALSE(Low.JumpTables.front().AnalysisOnly);
    EXPECT_EQ(Low.JumpTables.front().BaseAddr, TableBase(Table));
    EXPECT_EQ(Low.JumpTables.front().Targets, Expected);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  }

  for (const char *Name :
       {"jt_load_cltq", "jt_load_movsbq", "jt_load_movsbl"}) {
    SCOPED_TRACE(Name);
    const neverd::LowFunc Refused = Build(Name);
    EXPECT_FALSE(Refused.UnsafeIndirectBranchAddresses.empty());
    for (const neverd::JumpTable &Table : Refused.JumpTables)
      EXPECT_TRUE(Table.AnalysisOnly);
  }
}

static fs::path laneEntryPathsX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_lane_entry_paths.o";
}

// Each of two entry paths loads a byte with `movzbl` and compares it with
// `cmpb $0xac` (pcre2's set_start_bits), so no compare dominates the table
// load and the joined predecessor domain has to prove all 173 slots.  A
// sign-extended second byte, a second path without a compare, and a signed
// `jg` on that path each admit a value past the table, so those dispatches
// stay unresolved.
TEST_F(JTE_X86_64, ByteComparedOnEachEntryPathBoundsAJoinedDomain) {
  auto ImageOrErr = neverd::loadBinary(laneEntryPathsX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 173; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Joined = Build("jt_lane_paths");
  ASSERT_EQ(Joined.JumpTables.size(), 1u);
  EXPECT_FALSE(Joined.JumpTables.front().AnalysisOnly);
  EXPECT_EQ(Joined.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Joined.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Joined.UnsafeIndirectBranchAddresses.empty());

  for (const char *Name :
       {"jt_lane_paths_sext", "jt_lane_paths_open", "jt_lane_paths_signed"}) {
    SCOPED_TRACE(Name);
    const neverd::LowFunc Refused = Build(Name);
    EXPECT_FALSE(Refused.UnsafeIndirectBranchAddresses.empty());
    for (const neverd::JumpTable &Table : Refused.JumpTables)
      EXPECT_TRUE(Table.AnalysisOnly);
  }
}

static fs::path reloadCursorX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_reload_cursor.o";
}

// `cmpb $5, (%rbx); ja` bounds the byte under a loop cursor that the cases
// advance and call out past, and `movzbl (%rbx), %eax` reloads it as the
// index: the same address, unchanged in between, so the dispatch reads its six
// slots.  Reloading the next byte, or reloading after replacing the cursor,
// is not bounded by the compare and stays unresolved.
TEST_F(JTE_X86_64, ReloadThroughAnUnchangedCursorKeepsTheCompareBound) {
  auto ImageOrErr = neverd::loadBinary(reloadCursorX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 6; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Loop = Build("jt_reload_loop");
  ASSERT_EQ(Loop.JumpTables.size(), 1u);
  EXPECT_FALSE(Loop.JumpTables.front().AnalysisOnly);
  EXPECT_EQ(Loop.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Loop.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Loop.UnsafeIndirectBranchAddresses.empty());

  for (const char *Name : {"jt_reload_shifted", "jt_reload_rebased"}) {
    SCOPED_TRACE(Name);
    const neverd::LowFunc Refused = Build(Name);
    EXPECT_FALSE(Refused.UnsafeIndirectBranchAddresses.empty());
    for (const neverd::JumpTable &Table : Refused.JumpTables)
      EXPECT_TRUE(Table.AnalysisOnly);
  }
}

static fs::path flagsCarryX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_flags_carry.o";
}

// `cmp $7, %edx; jle L` leads to `L: movzbl ...; ja default`, whose `ja`
// reads the compare's flags (GCC jump threading in libzstd's sequence
// decoder).  The guard proof follows the flags back through the block's only
// predecessor, directly or through a relay block that keeps them, so both
// dispatches read their eight entries.  An index changed after the compare,
// or a second compare into the `ja` block that admits 101 values, leaves the
// dispatch unresolved.
TEST_F(JTE_X86_64, GuardReadsFlagsItsPredecessorCompareSet) {
  auto ImageOrErr = neverd::loadBinary(flagsCarryX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  // Each table holds eight entries and a zero word.
  const auto TableBase = [&](size_t Table) {
    return Rodata->VA + Table * 9 * 4;
  };
  const auto Entries = [&](size_t Table) {
    std::vector<neverd::va_t> Targets;
    for (size_t Slot = 0; Slot < 8; ++Slot) {
      const uint8_t *Bytes = Image.readVA(TableBase(Table) + Slot * 4, 4);
      if (!Bytes)
        return std::vector<neverd::va_t>{};
      int32_t Entry = 0;
      std::memcpy(&Entry, Bytes, sizeof(Entry));
      Targets.push_back(TableBase(Table) + static_cast<int64_t>(Entry));
    }
    return Targets;
  };
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  for (const auto &[Name, Table] :
       {std::pair{"jt_flags_carry", size_t(0)},
        std::pair{"jt_flags_carry_chain", size_t(1)}}) {
    SCOPED_TRACE(Name);
    const std::vector<neverd::va_t> Expected = Entries(Table);
    ASSERT_EQ(Expected.size(), 8u);
    const neverd::LowFunc Func = Build(Name);
    ASSERT_EQ(Func.JumpTables.size(), 1u);
    EXPECT_FALSE(Func.JumpTables.front().AnalysisOnly);
    EXPECT_EQ(Func.JumpTables.front().BaseAddr, TableBase(Table));
    EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
    EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());
  }

  for (const char *Name : {"jt_flags_stale_index", "jt_flags_two_paths"}) {
    SCOPED_TRACE(Name);
    const neverd::LowFunc Refused = Build(Name);
    EXPECT_FALSE(Refused.UnsafeIndirectBranchAddresses.empty());
    for (const neverd::JumpTable &Table : Refused.JumpTables)
      EXPECT_TRUE(Table.AnalysisOnly);
  }

  // The `ja` block whose address .data holds is entered with any flags, so
  // its guard bounds nothing and the eight slots are no proved table.
  const std::vector<neverd::va_t> RootedSlots = Entries(4);
  ASSERT_EQ(RootedSlots.size(), 8u);
  const neverd::LowFunc Rooted = Build("jt_flags_rooted");
  for (const neverd::JumpTable &Table : Rooted.JumpTables)
    EXPECT_TRUE(Table.AnalysisOnly || Table.Targets != RootedSlots);
}

static fs::path laneCarryX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_lane_carry.o";
}

// `movzbl (%rdi), %eax; cmp $9, %eax; ja` and, in a later block,
// `cmp $6, %al; ja` before the dispatch indexes with %rax (GCC in sqlite's
// sqlite3VdbeRecordCompareWithSkip).  The lane compare's block never writes
// %al, so the guard proof follows the blocks' only predecessors to the zero
// extension that ties the lane to the index, and both dispatches read seven
// entries rather than the ten the dword guard admits.  A second path into the
// lane compare that loads all of %rax, a load of all of %rax before both
// compares, or a write of %ah between them leaves the dispatch unresolved.
TEST_F(JTE_X86_64, LaneGuardFindsItsExtensionInAnEarlierBlock) {
  auto ImageOrErr = neverd::loadBinary(laneCarryX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  // Each table holds seven entries and a zero word.
  const auto TableBase = [&](size_t Table) {
    return Rodata->VA + Table * 8 * 4;
  };
  const auto Entries = [&](size_t Table) {
    std::vector<neverd::va_t> Targets;
    for (size_t Slot = 0; Slot < 7; ++Slot) {
      const uint8_t *Bytes = Image.readVA(TableBase(Table) + Slot * 4, 4);
      if (!Bytes)
        return std::vector<neverd::va_t>{};
      int32_t Entry = 0;
      std::memcpy(&Entry, Bytes, sizeof(Entry));
      Targets.push_back(TableBase(Table) + static_cast<int64_t>(Entry));
    }
    return Targets;
  };
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  for (const auto &[Name, Table] :
       {std::pair{"jt_lane_carry", size_t(0)},
        std::pair{"jt_lane_carry_chain", size_t(1)}}) {
    SCOPED_TRACE(Name);
    const std::vector<neverd::va_t> Expected = Entries(Table);
    ASSERT_EQ(Expected.size(), 7u);
    const neverd::LowFunc Func = Build(Name);
    ASSERT_EQ(Func.JumpTables.size(), 1u);
    EXPECT_FALSE(Func.JumpTables.front().AnalysisOnly);
    EXPECT_EQ(Func.JumpTables.front().BaseAddr, TableBase(Table));
    EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
    EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());
  }

  for (const char *Name :
       {"jt_lane_two_paths", "jt_lane_wide_load", "jt_lane_high_byte"}) {
    SCOPED_TRACE(Name);
    const neverd::LowFunc Refused = Build(Name);
    ASSERT_FALSE(Refused.Blocks.empty());
    EXPECT_FALSE(Refused.UnsafeIndirectBranchAddresses.empty());
    for (const neverd::JumpTable &Table : Refused.JumpTables)
      EXPECT_TRUE(Table.AnalysisOnly);
  }
}

static fs::path walkedExtendX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_walked_extend.o";
}

// `movl 0x18(%rdi), %eax` widens %eax into %rax, a block tests
// `(%eax - 4) & ~4` on the full register and branches away on 4 and 8, and
// the next block bounds %eax by ten before the dispatch indexes with %rax
// (GCC in a routine of bash's command printer).  The compare names the index
// lane, whose zero extension the proof finds in the earlier block, so its
// bound wins over the full-width test that only cuts holes, and the dispatch
// reads its ten entries.  A second path into the compare that loads all of
// %rax, a call between the load and the compare, or an address of the compare
// block that .data holds leaves the dispatch unresolved.
TEST_F(JTE_X86_64, LaneCompareBoundWinsOverAWideTest) {
  auto ImageOrErr = neverd::loadBinary(walkedExtendX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  // Each table holds ten entries and a zero word.
  const auto TableBase = [&](size_t Table) {
    return Rodata->VA + Table * 11 * 4;
  };
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 10; ++Slot) {
    const uint8_t *Bytes = Image.readVA(TableBase(0) + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(TableBase(0) + static_cast<int64_t>(Entry));
  }
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Func = Build("jt_walked_extend");
  ASSERT_EQ(Func.JumpTables.size(), 1u);
  EXPECT_FALSE(Func.JumpTables.front().AnalysisOnly);
  EXPECT_EQ(Func.JumpTables.front().BaseAddr, TableBase(0));
  EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());

  for (const char *Name : {"jt_walked_two_preds", "jt_walked_call"}) {
    SCOPED_TRACE(Name);
    const neverd::LowFunc Refused = Build(Name);
    ASSERT_FALSE(Refused.Blocks.empty());
    EXPECT_FALSE(Refused.UnsafeIndirectBranchAddresses.empty());
    for (const neverd::JumpTable &Table : Refused.JumpTables)
      EXPECT_TRUE(Table.AnalysisOnly);
  }

  // .data holds the address of jt_walked_rooted's compare block, so that
  // entry skips the extension and brings any %rax: its ten slots are no
  // proved table.
  const neverd::LowFunc Rooted = Build("jt_walked_rooted");
  ASSERT_FALSE(Rooted.Blocks.empty());
  for (const neverd::JumpTable &Table : Rooted.JumpTables)
    EXPECT_TRUE(Table.AnalysisOnly || Table.BaseAddr != TableBase(3));
}

static fs::path ownLabelDispatchX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_own_label_dispatch.o";
}

// A jump through a relative table of its function's own code that nothing
// bounds, as Rust compiles a `match` on a discriminant read from memory,
// dispatches by value on the labels the table's leading slots name: no table
// is published, and the jump traps on every other value.  The dispatch
// compares the slot, which holds each label as its offset from the table and
// is the same number in the lifted program.  A label whose code reads a
// register the caller keeps that no path to the jump has written is left out,
// an address inside an instruction ends what the table is taken to hold, a
// table address hoisted out of the loop is found where every path leaves it,
// a dispatch that code its labels reach enters with another table's address
// is withdrawn, and a table in writable memory gives no labels.
TEST_F(JTE_X86_64, AnUnboundedOwnLabelTableDispatchesByValue) {
  auto ImageOrErr = neverd::loadBinary(ownLabelDispatchX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  const auto Label = [&](neverd::va_t Table, size_t Slot) {
    const uint8_t *Bytes = Image.readVA(Table + Slot * 4, 4);
    int32_t Entry = 0;
    if (Bytes)
      std::memcpy(&Entry, Bytes, sizeof(Entry));
    return Table + static_cast<int64_t>(Entry);
  };
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  // jt_own_enum's table holds six slots and a zero word.
  const neverd::va_t Enum = Rodata->VA;
  const neverd::LowFunc Func = Build("jt_own_enum");
  EXPECT_TRUE(Func.JumpTables.empty());
  ASSERT_EQ(Func.ValueDispatches.size(), 1u);
  const neverd::JumpTable &Dispatch = Func.ValueDispatches.front();
  EXPECT_TRUE(Dispatch.ValueDispatch);
  EXPECT_TRUE(Dispatch.MutatedUnsafe);
  EXPECT_FALSE(Dispatch.HasBaseAddr);
  const std::vector<neverd::va_t> Labels{Label(Enum, 0), Label(Enum, 1),
                                         Label(Enum, 3)};
  EXPECT_EQ(Dispatch.Targets, Labels);
  ASSERT_EQ(Dispatch.CaseLabels.size(), Labels.size());
  for (size_t Case = 0; Case < Labels.size(); ++Case)
    EXPECT_EQ(Dispatch.CaseLabels[Case],
              static_cast<int32_t>(static_cast<uint32_t>(Labels[Case] - Enum)));
  ASSERT_EQ(Dispatch.SelectorUseRefs.size(), 1u);
  EXPECT_EQ(Dispatch.SelectorUseRefs.front().ExpectedOpcode,
            neverd::NdOp::LOAD);
  EXPECT_EQ(Dispatch.SelectorUseRefs.front().ExpectedSize, 4u);
  EXPECT_EQ(Func.UnsafeIndirectBranchAddresses.count(Dispatch.InsnAddr), 1u);

  // jt_own_kept's table holds three slots and a zero word after the first.
  const neverd::va_t Kept = Enum + 7 * 4;
  const neverd::LowFunc KeptFunc = Build("jt_own_kept");
  ASSERT_EQ(KeptFunc.ValueDispatches.size(), 1u);
  EXPECT_EQ(KeptFunc.ValueDispatches.front().Targets,
            std::vector<neverd::va_t>{Label(Kept, 0)});

  const neverd::va_t Inside = Kept + 4 * 4;
  const neverd::LowFunc InsideFunc = Build("jt_own_inside");
  ASSERT_EQ(InsideFunc.ValueDispatches.size(), 1u);
  EXPECT_EQ(InsideFunc.ValueDispatches.front().Targets,
            std::vector<neverd::va_t>{Label(Inside, 0)});

  const neverd::va_t Hoisted = Inside + 4 * 4;
  const neverd::LowFunc HoistedFunc = Build("jt_own_hoisted");
  ASSERT_EQ(HoistedFunc.ValueDispatches.size(), 1u);
  EXPECT_EQ(HoistedFunc.ValueDispatches.front().Targets,
            (std::vector<neverd::va_t>{Label(Hoisted, 0), Label(Hoisted, 1),
                                       Label(Hoisted, 2)}));

  const neverd::LowFunc Shared = Build("jt_own_shared");
  ASSERT_FALSE(Shared.Blocks.empty());
  EXPECT_TRUE(Shared.ValueDispatches.empty());
  EXPECT_TRUE(Shared.JumpTables.empty());

  const neverd::LowFunc Writable = Build("jt_own_writable");
  ASSERT_FALSE(Writable.Blocks.empty());
  EXPECT_TRUE(Writable.ValueDispatches.empty());
  EXPECT_TRUE(Writable.JumpTables.empty());

  // Every label of jt_own_join reads %r15 before a write on one path: the
  // read is the program's own, so both labels stay.  Its table follows the
  // three-word tables of jt_own_shared.
  const neverd::va_t Join = Hoisted + (4 + 3 + 3) * 4;
  const neverd::LowFunc JoinFunc = Build("jt_own_join");
  ASSERT_EQ(JoinFunc.ValueDispatches.size(), 1u);
  EXPECT_EQ(JoinFunc.ValueDispatches.front().Targets,
            (std::vector<neverd::va_t>{Label(Join, 0), Label(Join, 1)}));
}

static fs::path ownLabelDispatchWin64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_own_label_win64.obj";
}

// Win64 also keeps %rsi and %rdi.  A label that reads %rsi before any write
// reads the caller's value, so its edge is left out, and a table address in
// %rsi survives a call, so the jump after it still dispatches by value.
TEST_F(JTE_X86_64, AWin64OwnLabelDispatchKeepsRsiAndRdi) {
  const fs::path Path = ownLabelDispatchWin64Obj();
  if (!fs::exists(Path))
    GTEST_SKIP() << "Win64 fixture not built: " << Path;
  auto ImageOrErr = neverd::loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.abiFormat(), neverd::BinaryFormat::COFF);
  const neverd::Section *Rdata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rdata")
      Rdata = &Section;
  ASSERT_NE(Rdata, nullptr);
  const auto Label = [&](neverd::va_t Table, size_t Slot) {
    const uint8_t *Bytes = Image.readVA(Table + Slot * 4, 4);
    int32_t Entry = 0;
    if (Bytes)
      std::memcpy(&Entry, Bytes, sizeof(Entry));
    return Table + static_cast<int64_t>(Entry);
  };
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  // A COFF object's symbols carry no sizes: each function ends at the next
  // entry, which the lift pipeline hands the builder from discovery.
  std::set<neverd::va_t> Entries;
  for (const char *Name :
       {"jt_win64_kept", "jt_win64_call_keeps", "jt_win64_ext"}) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr) << Name;
    Entries.insert(Function->Addr);
  }
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  // jt_win64_kept's table holds three slots and a zero word.
  const neverd::va_t Kept = Rdata->VA;
  const neverd::LowFunc KeptFunc = Build("jt_win64_kept");
  ASSERT_EQ(KeptFunc.ValueDispatches.size(), 1u);
  EXPECT_EQ(KeptFunc.ValueDispatches.front().Targets,
            std::vector<neverd::va_t>{Label(Kept, 0)});

  const neverd::va_t Called = Kept + 4 * 4;
  const neverd::LowFunc CalledFunc = Build("jt_win64_call_keeps");
  ASSERT_EQ(CalledFunc.ValueDispatches.size(), 1u);
  EXPECT_EQ(CalledFunc.ValueDispatches.front().Targets,
            (std::vector<neverd::va_t>{Label(Called, 0), Label(Called, 1)}));
}

static fs::path ownLabelMachOObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_own_label_macho.o";
}

// Mach-O keeps a switch table in __text, right after its function's code, so
// the table's `lea` is a relocation-free reference into the function's own
// code. The table is data the jump reads, not a root: decoding mo_enum's
// table as code fails at its first slot. Its jump dispatches by value on the
// five labels, reading the slot through the rebuilt table, never through
// the table's stale address. A guarded table decodes no table bytes either,
// an ordinary table's read that stays in the output reads the rebuilt table
// as well, and an address in the code handed to a callee stays a root.
TEST_F(JTE_X86_64, AnOwnLabelTableInTheCodeIsReadNotDecoded) {
  auto ImageOrErr = neverd::loadBinary(ownLabelMachOObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_EQ(Image.Format, neverd::BinaryFormat::MachO);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  std::set<neverd::va_t> Entries;
  for (const char *Name : {"_mo_enum", "_mo_guarded", "_mo_kept",
                           "_mo_callback", "_mo_register"}) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr) << Name;
    Entries.insert(Function->Addr);
  }
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    neverd::CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };
  // The address a seven-byte RIP-relative `lea` at \p Lea names.
  const auto LeaTarget = [&](neverd::va_t Lea) -> neverd::va_t {
    const uint8_t *Bytes = Image.readVA(Lea, 7);
    if (!Bytes || Bytes[0] != 0x48 || Bytes[1] != 0x8d)
      return neverd::InvalidVA;
    int32_t Displacement = 0;
    std::memcpy(&Displacement, Bytes + 3, sizeof(Displacement));
    return Lea + 7 + static_cast<int64_t>(Displacement);
  };
  const auto Label = [&](neverd::va_t Table, size_t Slot) {
    const uint8_t *Bytes = Image.readVA(Table + Slot * 4, 4);
    int32_t Entry = 0;
    if (Bytes)
      std::memcpy(&Entry, Bytes, sizeof(Entry));
    return Table + static_cast<int64_t>(Entry);
  };
  const auto Refers = [](const neverd::LowFunc &Func, neverd::va_t Target) {
    return std::count(Func.CodeRefTargets.begin(), Func.CodeRefTargets.end(),
                      Target) != 0;
  };

  const neverd::va_t Enum = Image.findSymbol("_mo_enum")->Addr;
  const neverd::va_t Table = LeaTarget(Enum + 4);
  ASSERT_NE(Table, neverd::InvalidVA);
  const neverd::LowFunc Func = Build("_mo_enum");
  EXPECT_TRUE(Func.DecodeFailureAddresses.empty());
  EXPECT_TRUE(Func.JumpTables.empty());
  ASSERT_EQ(Func.ValueDispatches.size(), 1u);
  std::vector<neverd::va_t> Labels;
  for (size_t Slot = 0; Slot != 5; ++Slot)
    Labels.push_back(Label(Table, Slot));
  EXPECT_EQ(Func.ValueDispatches.front().Targets, Labels);
  // The dispatch reads its slot in the code at run time: the table is data
  // there, which the dispatch records, and no code reference.
  EXPECT_EQ(Func.ValueDispatches.front().SlotTableInCode, Table);
  EXPECT_FALSE(Refers(Func, Table));

  // The emitted slot read adds the index to the rebuilt table, never to its
  // number: `(... << 2)) + 0x34)` would read the stale address.
  const auto C = decompileToC(ownLabelMachOObj());
  ASSERT_EQ(C.exitCode, 0) << C.err;
  std::ifstream Out(tmpFile("decompiled.c"));
  const std::string Text((std::istreambuf_iterator<char>(Out)),
                         std::istreambuf_iterator<char>());
  // The body of the function \p Name defines: the line naming it that opens
  // a block, not its prototype.
  const auto FunctionBody = [&](const std::string &Name) -> std::string {
    for (size_t At = Text.find(Name + "("); At != std::string::npos;
         At = Text.find(Name + "(", At + 1)) {
      const size_t LineEnd = Text.find('\n', At);
      if (LineEnd == std::string::npos || LineEnd == 0 ||
          Text[LineEnd - 1] != '{')
        continue;
      return Text.substr(LineEnd, Text.find("\n}", LineEnd) - LineEnd);
    }
    return std::string();
  };
  const std::string EnumBody = FunctionBody("mo_enum");
  ASSERT_FALSE(EnumBody.empty()) << Text;
  EXPECT_EQ(EnumBody.find("not-decompiled"), std::string::npos) << EnumBody;
  EXPECT_NE(EnumBody.find("switch"), std::string::npos) << EnumBody;
  // A read of the stale number adds it to the index, `(...) + 0x34)`; a
  // read of the rebuilt table adds its offset to a global, `+ 0x34ULL)`.
  const auto Read = [](neverd::va_t Address, const char *Suffix) {
    char Buffer[32];
    std::snprintf(Buffer, sizeof(Buffer), " + 0x%llX%s)",
                  static_cast<unsigned long long>(Address), Suffix);
    return std::string(Buffer);
  };
  const auto StaleRead = [&](neverd::va_t Address) {
    return ")" + Read(Address, "");
  };
  EXPECT_EQ(EnumBody.find(StaleRead(Table)), std::string::npos) << EnumBody;
  EXPECT_NE(EnumBody.find(Read(Table, "ULL")), std::string::npos) << EnumBody;
  // mo_kept's ordinary table read stays in the output, as it stores the
  // slot: it reads the rebuilt table too.
  const neverd::va_t KeptTable =
      LeaTarget(Image.findSymbol("_mo_kept")->Addr + 7);
  ASSERT_NE(KeptTable, neverd::InvalidVA);
  const std::string KeptText = FunctionBody("mo_kept");
  ASSERT_FALSE(KeptText.empty()) << Text;
  EXPECT_NE(KeptText.find(Read(KeptTable, "ULL")), std::string::npos)
      << KeptText;
  EXPECT_EQ(KeptText.find(StaleRead(KeptTable)), std::string::npos) << KeptText;

  const neverd::LowFunc Guarded = Build("_mo_guarded");
  EXPECT_TRUE(Guarded.DecodeFailureAddresses.empty());
  EXPECT_EQ(Guarded.JumpTables.size() + Guarded.ValueDispatches.size(), 1u);

  const neverd::va_t Callback = Image.findSymbol("_mo_callback")->Addr;
  const neverd::va_t Handler = LeaTarget(Callback + 1);
  ASSERT_NE(Handler, neverd::InvalidVA);
  const neverd::LowFunc CallbackFunc = Build("_mo_callback");
  EXPECT_TRUE(std::any_of(CallbackFunc.Blocks.begin(),
                          CallbackFunc.Blocks.end(),
                          [&](const neverd::LowBlock &Block) {
                            return Block.StartAddr == Handler;
                          }));
  EXPECT_TRUE(Refers(CallbackFunc, Handler));
}

static fs::path scalarRetractedX64So() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_scalar_retracted.so";
}

// A state machine whose first state is a constant, as zlib's inflateBack
// starts at `mode = TYPE`: exact scalar recovery first takes the dispatch as a
// direct branch to slot 0, then withdraws that guess once the cases loop back
// with other states.  The ordinary resolver proves the guarded four-slot table
// on the completed graph, and the withdrawn guess no longer leaves that proved
// dispatch unsafe for switch lowering.  An unguarded dispatch whose next state
// comes from memory stays unsafe.
TEST_F(JTE_X86_64, WithdrawnScalarGuessKeepsTheProvedTable) {
  const fs::path Path = scalarRetractedX64So();
  if (!fs::exists(Path))
    GTEST_SKIP() << "ld.lld did not link " << Path.string();
  auto ImageOrErr = neverd::loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 4; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Machine = Build("jt_scalar_retracted");
  ASSERT_EQ(Machine.JumpTables.size(), 1u);
  EXPECT_FALSE(Machine.JumpTables.front().AnalysisOnly);
  EXPECT_EQ(Machine.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Machine.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Machine.UnsafeIndirectBranchAddresses.empty());

  const neverd::LowFunc Unbounded = Build("jt_scalar_unbounded");
  EXPECT_FALSE(Unbounded.UnsafeIndirectBranchAddresses.empty());
  for (const neverd::JumpTable &Table : Unbounded.JumpTables)
    EXPECT_TRUE(Table.AnalysisOnly);
}

static fs::path fixedConstantIndexX64Exe() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_fixed_constant_index.exe";
}

// An image that runs at its link address holds the addresses its absolute
// table stores, so a constant index makes the jump a branch to the one label
// that word names, as the Go 1.20 and 1.21 runtimes compile it.
TEST_F(JTE_X86_64, AConstantIndexIntoAFixedImageTableBranchesToItsLabel) {
  const fs::path Path = fixedConstantIndexX64Exe();
  if (!fs::exists(Path))
    GTEST_SKIP() << "ld.lld did not link " << Path.string();
  auto ImageOrErr = neverd::loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_TRUE(Image.LoadsAtLinkAddress);
  const neverd::Symbol *Table = Image.findSymbol("fixed_table");
  ASSERT_NE(Table, nullptr);
  const auto Label = [&](size_t Slot) {
    const uint8_t *Bytes = Image.readVA(Table->Addr + Slot * 8, 8);
    uint64_t Entry = 0;
    if (Bytes)
      std::memcpy(&Entry, Bytes, sizeof(Entry));
    return static_cast<neverd::va_t>(Entry);
  };
  const neverd::Symbol *Function = Image.findSymbol("fixed_const_index");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Func =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  std::set<neverd::va_t> Starts;
  for (const neverd::LowBlock &Block : Func.Blocks) {
    Starts.insert(Block.StartAddr);
    for (const neverd::LowOp &Op : Block.Ops)
      EXPECT_NE(Op.Opcode, neverd::NdOp::INDIR_BR)
          << "unresolved jump at 0x" << std::hex << Op.Addr;
  }
  EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());
  EXPECT_EQ(Starts.count(Label(5)), 1u);
  EXPECT_EQ(Starts.count(Label(4)), 0u);
  EXPECT_EQ(Starts.count(Label(6)), 0u);
}

static fs::path scaleAfterExtendX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_scale_after_extend.o";
}

// liblzma's decoder bounds a structure field in memory, reloads it into RCX
// through the implicit zero-extend of `movl 0x10(%rdi), %ecx`, and scales RCX
// in the table load's own instruction.  The address proof takes that scale
// straight from the extended register instead of asking every same-scale
// operation of the function whether it carries the index: one case scales a
// value at the end of a chain deeper than any value query follows, which made
// that whole batch incomplete once the table's targets were decoded.  Writing
// CL between the reload and the table load makes the index 5, and that
// dispatch stays unresolved.
TEST_F(JTE_X86_64, TableAddressScalesTheExtendedIndexRegister) {
  auto ImageOrErr = neverd::loadBinary(scaleAfterExtendX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 4; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    if (!Function)
      return neverd::LowFunc{};
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Extended = Build("jt_scale_after_extend");
  ASSERT_EQ(Extended.JumpTables.size(), 1u);
  EXPECT_FALSE(Extended.JumpTables.front().AnalysisOnly);
  EXPECT_EQ(Extended.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Extended.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Extended.UnsafeIndirectBranchAddresses.empty());

  const neverd::LowFunc Overwritten = Build("jt_scale_after_overwrite");
  EXPECT_FALSE(Overwritten.UnsafeIndirectBranchAddresses.empty());
  for (const neverd::JumpTable &Table : Overwritten.JumpTables)
    EXPECT_TRUE(Table.AnalysisOnly);
}

static fs::path aliasShareX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_alias_share.o";
}

// A byte-code walk shaped like pcre2's find_minlength: 64 cases each keep a
// running maximum with `cmova` before looping back to the guarded dispatch,
// and every such select proposes a predicated index alias for the guard.
// Those queries only add index alternatives and cost about 10 Mi here.  With
// a 14 Mi candidate account they may spend only their share of it, so the
// guard still bounds the index and the dispatch reads its 64 slots.
// Charged in full, the batch spent the account the guard proof needed.
TEST_F(JTE_X86_64, AliasQueriesSpendOnlyTheirShareOfTheCandidateAccount) {
  auto ImageOrErr = neverd::loadBinary(aliasShareX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 64; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  const neverd::Symbol *Function = Image.findSymbol("jt_alias_share");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  Builder.setMaskFixedPointEvidenceBudgetForTesting(size_t{14} << 20);
  const neverd::LowFunc Func =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Func.JumpTables.size(), 1u);
  EXPECT_FALSE(Func.JumpTables.front().AnalysisOnly);
  EXPECT_EQ(Func.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());
}

static fs::path guardSessionX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_guard_session.o";
}

// A byte dispatch behind 24 controlling compares, the shape of pcre2's
// pattern converter.  Each guard query session here may spend a match
// allowance of 2000, which the session over every condition overruns, so
// that session answers none of its queries.  The compare that names the
// index, `cmpl $5, %ecx; ja` after `movzbl (%rdi), %ecx`, is then asked
// alone and still bounds the six slots.
TEST_F(JTE_X86_64, CompareQueriesOutliveAnUnfinishedGuardSession) {
  auto ImageOrErr = neverd::loadBinary(guardSessionX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 6; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  const neverd::Symbol *Function = Image.findSymbol("jt_many_guards");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  Builder.setGuardQueryMatchEvidenceBudgetForTesting(2000);
  const neverd::LowFunc Func =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Func.JumpTables.size(), 1u);
  EXPECT_FALSE(Func.JumpTables.front().AnalysisOnly);
  EXPECT_EQ(Func.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());
}

static fs::path laneIdentityX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_lane_identity.o";
}

// Each dispatch here sits behind 24 controlling compares, and each guard
// query session may spend a match allowance of 2000, so only the queries of
// the compare that names the index, asked alone, can bound a table.  The
// index takes the compared lane after the guard: `movzbl %sil, %esi` after
// `cmpb $5, %sil; ja` (a zero-extend into a temporary, a copy of it into
// ESI, and ESI's own zero-extend into RSI, the shape of pcre2's
// parse_regex), or `movl %r11d, %eax` after `cmpl $5, %r11d; ja`.  The
// twins change the lane between the guard and the index (`incb %sil`,
// `incl %r11d`): that index is no compared value, and their dispatches,
// which would read the trailing zero word, stay unresolved.
TEST_F(JTE_X86_64, IndexTakesTheComparedLaneAfterTheGuard) {
  auto ImageOrErr = neverd::loadBinary(laneIdentityX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  // Four tables of six entries and a zero word each, in function order.
  constexpr uint64_t TableBytes = 7 * 4;
  for (const auto &[Name, TableIndex, Resolved] :
       {std::tuple{"jt_lane_extend_after_guard", 0u, true},
        std::tuple{"jt_lane_changed_after_guard", 1u, false},
        std::tuple{"jt_copy_after_guard", 2u, true},
        std::tuple{"jt_copy_changed_after_guard", 3u, false}}) {
    SCOPED_TRACE(Name);
    const neverd::va_t TableVA = Rodata->VA + TableIndex * TableBytes;
    std::vector<neverd::va_t> Expected;
    for (size_t Slot = 0; Slot < 6; ++Slot) {
      const uint8_t *Bytes = Image.readVA(TableVA + Slot * 4, 4);
      ASSERT_NE(Bytes, nullptr);
      int32_t Entry = 0;
      std::memcpy(&Entry, Bytes, sizeof(Entry));
      Expected.push_back(TableVA + static_cast<int64_t>(Entry));
    }
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    Builder.setGuardQueryMatchEvidenceBudgetForTesting(2000);
    const neverd::LowFunc Func =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    if (!Resolved) {
      EXPECT_TRUE(Func.JumpTables.empty());
      continue;
    }
    ASSERT_EQ(Func.JumpTables.size(), 1u);
    EXPECT_FALSE(Func.JumpTables.front().AnalysisOnly);
    EXPECT_EQ(Func.JumpTables.front().BaseAddr, TableVA);
    EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
    EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());
  }
}

static fs::path memoryReloadX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_memory_reload.o";
}

// pcre2_dfa_match compares a byte in memory and reloads it as the table index
// (`cmpb $0xc,0x2(%r11); ja; movzbl 0x2(%r11),%edx`). The reload reads the
// compared byte, so the guard bounds the index without its value query: with
// a guard-session allowance too small for that query, jt_mem_reload still
// reads its six slots. A store or an address-register write between the two
// loads, another displacement or width, a sign-extending reload of a byte the
// guard admits past 0x7f, a call or a change after the reload, a second way
// into the reload block and a reload block whose address is data each keep
// the dispatch unproved with the full allowance.
TEST_F(JTE_X86_64, AReloadOfTheComparedByteIsTheIndex) {
  auto ImageOrErr = neverd::loadBinary(memoryReloadX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  // jt_mem_reload's table comes first: six entries and a zero word.
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 6; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  const neverd::Symbol *Reload = Image.findSymbol("jt_mem_reload");
  ASSERT_NE(Reload, nullptr);
  for (const bool SmallSession : {false, true}) {
    SCOPED_TRACE(SmallSession);
    neverd::CFGBuilder Builder;
    if (SmallSession)
      Builder.setGuardQueryMatchEvidenceBudgetForTesting(2000);
    const neverd::LowFunc Func =
        Builder.build(Image, Decoder, Reload->Addr, Reload->Name);
    ASSERT_EQ(Func.JumpTables.size(), 1u);
    EXPECT_FALSE(Func.JumpTables.front().AnalysisOnly);
    EXPECT_EQ(Func.JumpTables.front().BaseAddr, Rodata->VA);
    EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
    EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());
  }
  for (const char *Name :
       {"jt_mem_reload_store", "jt_mem_reload_carrier", "jt_mem_reload_disp",
        "jt_mem_reload_wide", "jt_mem_reload_signed", "jt_mem_reload_call",
        "jt_mem_reload_partial", "jt_mem_reload_second_pred",
        "jt_mem_reload_rooted"}) {
    SCOPED_TRACE(Name);
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Func =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    for (const neverd::JumpTable &Table : Func.JumpTables)
      EXPECT_TRUE(Table.AnalysisOnly);
  }
}

static fs::path tokenLoopX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_token_loop.o";
}

// A lexer-shaped loop: 64 arms each compute the next token in %r13d with
// their own arithmetic and return to one guarded dispatch on it, the shape
// of bash's read_token (`lea -0x107(%r13), %eax; cmp $63, %eax; ja`, then
// `movslq (%rcx,%rax,4)` from a `lea`'d table).  The token's whole value
// merges 64 loop-carried definitions, and no proof of the dispatch needs
// it: the target role's lexical pass follows only chains from the table
// load's derived occurrences, the address proof asks only the order whose
// dynamic operand is the authenticated index, and the guard's session over
// the loop condition and the bound runs on a share of the candidate
// account.  With a 14 Mi account the dispatch reads its 64 slots only when
// both proofs skip the token (they needed 16 and 19.5 Mi); with 20 Mi a
// guard session that finished on the whole account left the address and
// domain proofs too little.
TEST_F(JTE_X86_64, LoopCarriedTokenDispatchFitsASmallCandidateAccount) {
  auto ImageOrErr = neverd::loadBinary(tokenLoopX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Slot = 0; Slot < 64; ++Slot) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Slot * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  const neverd::Symbol *Function = Image.findSymbol("jt_token_loop");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  for (const size_t Account : {size_t{14} << 20, size_t{20} << 20}) {
    SCOPED_TRACE(Account);
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Account);
    const neverd::LowFunc Func =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    ASSERT_EQ(Func.JumpTables.size(), 1u);
    EXPECT_FALSE(Func.JumpTables.front().AnalysisOnly);
    EXPECT_EQ(Func.JumpTables.front().BaseAddr, Rodata->VA);
    EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
    EXPECT_TRUE(Func.UnsafeIndirectBranchAddresses.empty());
  }
}

// `masked_byte_dispatch` bounds `sil & 0xf` with `andb $0xf,%al; cmpb $0xc,%al;
// ja`, then indexes its 13-entry table with `movzbl %sil,%eax; andl $0xf,%eax`.
// The guard's byte is the low byte of that index, so the table keeps the
// guard's 13 entries, not the 16 the mask allows: the words after the table
// are no entries.
TEST_F(JTE_X86_64, MaskedByteGuardBoundsAWideMaskIndex) {
  auto ImageOrErr = neverd::loadBinary(maskedByteX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("masked_byte_dispatch");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < 13; ++Case) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Case * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Low.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

// `byte_switch` reads its 256-entry table with a zero-extended byte that it
// spills and reloads, as clang -O0 does for a switch on an unsigned char that
// covers every value. No compare and no mask bounds the index; the zero
// extension does.
TEST_F(JTE_X86_64, ByteZeroExtensionBoundsATableWithoutAGuard) {
  auto ImageOrErr = neverd::loadBinary(byteSwitchX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("byte_switch");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Byte = 0; Byte < 256; ++Byte) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Byte * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Low.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

// Every case of `evaluate` calls `evaluate`. Such a call enters at the
// function's entry, as every invocation does, so it reaches the dispatch only
// through the guard; only a call to an interior address is another entry.
// The table holds offsets from its base, which is the start of .rodata; the
// loader writes them from the object's relocations.
TEST_F(JTE_X86_64, RecursiveCallsKeepTheRelativeTable) {
  auto ImageOrErr = neverd::loadBinary(recursiveSwitchX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const neverd::Symbol *Function = Image.findSymbol("evaluate");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  constexpr size_t Cases = 6;
  ASSERT_NE(Rodata, nullptr);

  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const neverd::JumpTable &Table = Low.JumpTables.front();
  EXPECT_EQ(Table.BaseAddr, Rodata->VA);
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < Cases; ++Case) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Case * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }
  EXPECT_EQ(Table.Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

struct COFFImageRelativeRVASwitchOptions {
  bool ScalarStorageBase = false;
  bool ScalarTargetBase = false;
  bool UseNonParameterIndex = false;
  bool RelocatedTableSlot = false;
};

static neverd::BinaryImage
makeCOFFImageRelativeRVASwitch(COFFImageRelativeRVASwitchOptions Options = {}) {
  constexpr neverd::va_t ImageBase = 0x140000000;
  constexpr neverd::va_t FunctionVA = ImageBase + 0x1000;
  constexpr neverd::va_t TableVA = ImageBase + 0x1100;
  constexpr size_t TableOffset = TableVA - FunctionVA;

  neverd::BinaryImage Image;
  Image.Arch = neverd::Arch::X64;
  Image.Bits = neverd::Bitness::Bits64;
  Image.Format = neverd::BinaryFormat::COFF;
  Image.Base = ImageBase;
  Image.Entry = FunctionVA;

  neverd::Segment Text;
  Text.Name = ".text";
  Text.VA = FunctionVA;
  Text.Size = TableOffset + 6 * sizeof(uint32_t);
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0x90);
  std::vector<uint8_t> DispatchBytes;
  auto AppendU32 = [&](uint32_t Value) {
    for (unsigned Byte = 0; Byte < sizeof(Value); ++Byte)
      DispatchBytes.push_back(static_cast<uint8_t>(Value >> (Byte * 8)));
  };
  auto AppendU64 = [&](uint64_t Value) {
    for (unsigned Byte = 0; Byte < sizeof(Value); ++Byte)
      DispatchBytes.push_back(static_cast<uint8_t>(Value >> (Byte * 8)));
  };
  auto AppendImageBaseLEA = [&](uint8_t REX, uint8_t ModRM) {
    const neverd::va_t NextInstruction = FunctionVA + DispatchBytes.size() + 7;
    const int64_t Displacement =
        static_cast<int64_t>(ImageBase) - static_cast<int64_t>(NextInstruction);
    EXPECT_GE(Displacement, std::numeric_limits<int32_t>::min());
    EXPECT_LE(Displacement, std::numeric_limits<int32_t>::max());
    DispatchBytes.insert(DispatchBytes.end(), {REX, 0x8d, ModRM});
    AppendU32(static_cast<uint32_t>(Displacement));
  };

  if (!Options.UseNonParameterIndex)
    DispatchBytes.insert(DispatchBytes.end(),
                         {0x89, 0xc9}); // mov ecx, ecx; defines all of rcx
  DispatchBytes.insert(
      DispatchBytes.end(),
      {0x83, Options.UseNonParameterIndex ? uint8_t{0xf8} : uint8_t{0xf9},
       0x05}); // cmp eax/ecx, 5
  const size_t BranchNextOffset = DispatchBytes.size() + 6;
  EXPECT_LE(BranchNextOffset, size_t{0x40});
  DispatchBytes.insert(DispatchBytes.end(), {0x0f, 0x87});
  AppendU32(static_cast<uint32_t>(0x40 - BranchNextOffset)); // ja default
  if (Options.ScalarStorageBase) {
    DispatchBytes.insert(DispatchBytes.end(), {0x48, 0xba});
    AppendU64(ImageBase); // movabs rdx, image base
  } else {
    AppendImageBaseLEA(0x48, 0x15); // lea rdx, image base
  }
  DispatchBytes.insert(
      DispatchBytes.end(),
      {0x8b, 0x8c, Options.UseNonParameterIndex ? uint8_t{0x82} : uint8_t{0x8a},
       0x00, 0x11, 0x00, 0x00}); // mov ecx,[rdx+rax/rcx*4+1100h]
  if (Options.ScalarTargetBase) {
    DispatchBytes.insert(DispatchBytes.end(), {0x49, 0xb8});
    AppendU64(ImageBase); // movabs r8, image base
  } else {
    AppendImageBaseLEA(0x4c, 0x05); // lea r8, image base
  }
  DispatchBytes.insert(DispatchBytes.end(), {0x49, 0x03, 0xc8, // add rcx, r8
                                             0xff, 0xe1});     // jmp rcx
  EXPECT_LE(DispatchBytes.size(), size_t{0x30});
  std::copy(DispatchBytes.begin(), DispatchBytes.end(), Text.Data.begin());

  const std::array<uint32_t, 6> TargetRVAs{0x1030, 0x1032, 0x1034,
                                           0x1036, 0x1038, 0x103a};
  for (size_t I = 0; I < TargetRVAs.size(); ++I) {
    Text.Data[0x30 + I * 2] = 0xc3;
    const uint32_t RVA = TargetRVAs[I];
    for (unsigned Byte = 0; Byte < sizeof(RVA); ++Byte)
      Text.Data[TableOffset + I * sizeof(RVA) + Byte] =
          static_cast<uint8_t>(RVA >> (Byte * 8));
  }
  Text.Data[0x40] = 0xc3;
  Image.Segments.push_back(std::move(Text));

  neverd::Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = FunctionVA;
  TextSection.Size = TableOffset + 6 * sizeof(uint32_t);
  TextSection.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Image.Sections.push_back(std::move(TextSection));
  if (Options.RelocatedTableSlot)
    Image.Relocations.push_back(neverd::RelocationEntry{.Address = TableVA});

  neverd::Symbol Function = neverd::Symbol::makeFunc(FunctionVA, 0x41);
  Function.Name = "coff_image_relative_rva_switch";
  Image.Symbols.push_back(std::move(Function));
  Image.KnownCodeRanges.emplace_back(FunctionVA, FunctionVA + 0x41);
  return Image;
}

TEST_F(JTE_X86_64, CompactPDataCountsAllKnownEntriesForEvidenceWork) {
  constexpr neverd::va_t ImageBase = 0x140000000;
  constexpr neverd::va_t FunctionVA = ImageBase + 0x1000;
  neverd::BinaryImage Image = makeCOFFImageRelativeRVASwitch();
  Image.LoadOnlyFunctionEntries.insert(FunctionVA);
  Image.COFFPDataRecords = {{0x1000, 0x1041, 0, 0},
                            {0x3000, 0x3020, 0, 0},
                            {0x4000, 0x4020, 0, 0},
                            {0x5000, 0x5020, 0, 0}};
  neverd::Segment Other;
  Other.VA = ImageBase + 0x4000;
  Other.Size = Other.FileSz = 0x20;
  Other.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Other.Data.assign(Other.Size, 0xcc);
  Other.Data.front() = 0xc3;
  neverd::Section OtherSection;
  OtherSection.VA = Other.VA;
  OtherSection.Size = OtherSection.FileSz = Other.Size;
  OtherSection.Flags = Other.Flags;
  Image.Sections.push_back(OtherSection);
  Image.Segments.push_back(std::move(Other));
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const std::set<neverd::va_t> FunctionEntries{FunctionVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  (void)Builder.build(Image, Decoder, FunctionVA,
                      "coff_image_relative_rva_switch");
  EXPECT_TRUE(Builder.isKnownFunctionEntry(FunctionVA));
  EXPECT_TRUE(Builder.isKnownFunctionEntry(ImageBase + 0x4000));
  // Unmapped records still cost evidence work without becoming callable
  // entries. Restricted loading must not undercharge the directory search.
  EXPECT_FALSE(Builder.isKnownFunctionEntry(ImageBase + 0x3000));
  EXPECT_FALSE(Builder.isKnownFunctionEntry(ImageBase + 0x5000));
  EXPECT_EQ(Builder.knownFunctionEntryCount(), Image.COFFPDataRecords.size());
}

TEST_F(JTE_X86_64, RecoversExactCOFFImageRelativeRVASwitch) {
  constexpr neverd::va_t ImageBase = 0x140000000;
  constexpr neverd::va_t FunctionVA = ImageBase + 0x1000;
  constexpr neverd::va_t TableVA = ImageBase + 0x1100;
  const std::vector<neverd::va_t> ExpectedTargets{
      ImageBase + 0x1030, ImageBase + 0x1032, ImageBase + 0x1034,
      ImageBase + 0x1036, ImageBase + 0x1038, ImageBase + 0x103a};

  auto Recover = [&](COFFImageRelativeRVASwitchOptions Options = {}) {
    neverd::BinaryImage Image = makeCOFFImageRelativeRVASwitch(Options);
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const std::set<neverd::va_t> FunctionEntries{FunctionVA};
    Builder.setKnownFuncEntries(&FunctionEntries);
    return Builder.build(Image, Decoder, FunctionVA,
                         "coff_image_relative_rva_switch");
  };

  const neverd::LowFunc Exact = Recover();
  ASSERT_EQ(Exact.JumpTables.size(), 1u);
  const neverd::JumpTable &Table = Exact.JumpTables.front();
  EXPECT_EQ(Table.BaseAddr, TableVA);
  EXPECT_TRUE(Table.HasBaseAddr);
  EXPECT_EQ(Table.EntrySize, sizeof(uint32_t));
  EXPECT_TRUE(Table.IsRelative);
  EXPECT_FALSE(Table.IsSigned);
  EXPECT_TRUE(Table.HasTargetBase);
  EXPECT_EQ(Table.TargetBase, ImageBase);
  EXPECT_TRUE(Table.IsPEImageRelativeRVA);
  EXPECT_EQ(Table.Targets, ExpectedTargets);
  EXPECT_FALSE(lowFunctionHasOpcode(Exact, neverd::NdOp::INDIR_CALL));

  auto ExpectRejected = [&](COFFImageRelativeRVASwitchOptions Options,
                            const char *Reason) {
    SCOPED_TRACE(Reason);
    EXPECT_TRUE(Recover(Options).JumpTables.empty());
  };
  ExpectRejected({.ScalarStorageBase = true},
                 "scalar storage base cannot borrow address provenance");
  ExpectRejected({.ScalarTargetBase = true},
                 "scalar target base cannot borrow address provenance");
  ExpectRejected({.UseNonParameterIndex = true},
                 "non-parameter high bits have no Win64 ABI certificate");
  ExpectRejected({.RelocatedTableSlot = true},
                 "PE RVA slots cannot carry mixed relocation provenance");
}

TEST_F(JTE_X86_64, COFFBorrowedFrameReloadReachesVerifiedLLVM) {
  constexpr neverd::va_t ImageBase = 0x140000000;
  constexpr neverd::va_t Entry = ImageBase + 0x1000;
  auto Make = [&](bool DifferentField) {
    auto Image = makeCOFFImageRelativeRVASwitch();
    auto &Text = Image.Segments.front();
    Text.Size = 0x100 + 7 * sizeof(uint32_t);
    Text.Data.assign(Text.Size, 0xcc);
    Image.Sections.front().Size = Text.Size;
    Image.Symbols.front().Size = 0xe0;
    Image.KnownCodeRanges = {{Entry, Entry + 0xe0}};
    // The finally-funclet shape in XCPT4: RBP borrows the parent's frame,
    // the guard reloads its field, and the dispatch loads unsigned PE RVAs.
    const uint8_t Code[] = {
        0x55,                                     // push rbp
        0x48, 0x83, 0xec, 0x20,                   // sub rsp,32
        0x48, 0x89, 0xd5,                         // mov rbp,rdx
        0x83, 0x7d, 0x24, 0x05,                   // cmp dword [rbp+36],5
        0x0f, 0x87, 0xbe, 0,    0,    0,          // ja default (+0xd0)
        0x48, 0x63, 0x45, 0x24,                   // movsxd rax,[rbp+36]
        0x48, 0x8d, 0x0d, 0xe3, 0xef, 0xff,       // lea rcx,image base
        0xff, 0x8b, 0x84, 0x81, 0,    0x11, 0, 0, // mov eax,[rcx+rax*4+0x1100]
        0x48, 0x01, 0xc8,                         // add rax,rcx
        0xff, 0xe0};                              // jmp rax
    std::copy(std::begin(Code), std::end(Code), Text.Data.begin());
    if (DifferentField)
      Text.Data[21] = 40;
    for (uint8_t I = 0; I != 8; ++I) {
      const size_t Offset = 0x60 + I * 16;
      const uint8_t Return[] = {0xb8, I,    0,    0,    0,    // mov eax,I
                                0x48, 0x83, 0xc4, 0x20, 0x5d, // restore frame
                                0xc3};
      std::copy(std::begin(Return), std::end(Return),
                Text.Data.begin() + Offset);
      if (I < 7) {
        const uint32_t RVA = 0x1000 + Offset;
        for (unsigned Byte = 0; Byte != 4; ++Byte)
          Text.Data[0x100 + I * 4 + Byte] =
              static_cast<uint8_t>(RVA >> (Byte * 8));
      }
    }
    return Image;
  };
  for (bool DifferentField : {false, true}) {
    SCOPED_TRACE(DifferentField);
    auto Image = Make(DifferentField);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low = Builder.build(Image, Decoder, Entry, "funclet");
    if (DifferentField) {
      EXPECT_TRUE(Low.JumpTables.empty());
      continue;
    }
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_TRUE(Low.JumpTables.front().IsPEImageRelativeRVA);
    EXPECT_EQ(
        Low.JumpTables.front().Targets,
        (std::vector<neverd::va_t>{Entry + 0x60, Entry + 0x70, Entry + 0x80,
                                   Entry + 0x90, Entry + 0xa0, Entry + 0xb0}));
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
    auto Run = runPipelineWithEvidenceBudget(
        Image, neverd::limits::kMaxJumpTableEvidenceWork);
    ASSERT_TRUE(Run.Result.Error.empty()) << Run.Result.Error;
    ASSERT_NE(Run.Result.LlvmModule, nullptr);
    EXPECT_FALSE(llvm::verifyModule(*Run.Result.LlvmModule, &llvm::errs()));
  }
}

namespace {
enum class ColdTargetOwner { None, FramelessLeaf, FramedLeaf, ChainedFragment };

/// The RVA switch above with case \p Index moved to a `ret` 2 MiB away, the
/// way MSVC moves cold switch arms to the end of the section.
neverd::BinaryImage makeCOFFRVASwitchWithColdCase(size_t Index,
                                                  ColdTargetOwner Owner) {
  constexpr neverd::va_t ImageBase = 0x140000000;
  constexpr neverd::va_t FunctionVA = ImageBase + 0x1000;
  constexpr neverd::va_t TableVA = ImageBase + 0x1100;
  constexpr neverd::va_t ColdVA = ImageBase + 0x201000;
  neverd::BinaryImage Image = makeCOFFImageRelativeRVASwitch();
  neverd::Segment &Text = Image.Segments.front();
  const uint32_t ColdRVA = static_cast<uint32_t>(ColdVA - ImageBase);
  for (unsigned Byte = 0; Byte < sizeof(ColdRVA); ++Byte)
    Text.Data[TableVA - FunctionVA + Index * sizeof(ColdRVA) + Byte] =
        static_cast<uint8_t>(ColdRVA >> (Byte * 8));

  neverd::Segment Cold;
  Cold.Name = ".text$x";
  Cold.VA = ColdVA;
  Cold.Size = 0x10;
  Cold.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Cold.Data.assign(Cold.Size, 0xcc);
  Cold.Data[0] = 0xc3;
  Image.Segments.push_back(std::move(Cold));
  neverd::Section ColdSection;
  ColdSection.Name = ".text$x";
  ColdSection.VA = ColdVA;
  ColdSection.Size = 0x10;
  ColdSection.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Image.Sections.push_back(std::move(ColdSection));
  if (Owner == ColdTargetOwner::None)
    return Image;

  neverd::ExceptionFunction Primary;
  Primary.Kind = neverd::RuntimeFunctionKind::Primary;
  Primary.CodeRange = {FunctionVA, FunctionVA + 0x41};
  Primary.Encoding = neverd::ExceptionEncoding::X64UnwindV1;
  Primary.UnwindVersion = 1;
  if (Owner != ColdTargetOwner::FramelessLeaf) {
    neverd::UnwindOperation Alloc;
    Alloc.Kind = neverd::UnwindOperationKind::AllocateSmall;
    Alloc.CodeOffset = 4;
    Alloc.StackOffset = 0x28;
    Primary.UnwindOperations.push_back(Alloc);
  }
  Image.ExceptionMetadata.Functions.push_back(std::move(Primary));
  if (Owner == ColdTargetOwner::ChainedFragment) {
    neverd::ExceptionFunction Fragment;
    Fragment.Kind = neverd::RuntimeFunctionKind::Chained;
    Fragment.CodeRange = {ColdVA, ColdVA + 0x10};
    Fragment.Encoding = neverd::ExceptionEncoding::X64UnwindV1;
    Fragment.UnwindVersion = 1;
    Fragment.ChainedPrimaryRange =
        neverd::ExceptionAddressRange{FunctionVA, FunctionVA + 0x41};
    Fragment.PrimaryFunctionIndex = 0;
    Image.ExceptionMetadata.Functions.push_back(std::move(Fragment));
  }
  Image.ExceptionMetadata.rebuildIndex();
  return Image;
}

std::vector<neverd::va_t> recoverColdCaseSwitch(size_t Index,
                                                ColdTargetOwner Owner) {
  constexpr neverd::va_t FunctionVA = 0x140001000;
  neverd::BinaryImage Image = makeCOFFRVASwitchWithColdCase(Index, Owner);
  neverd::Decoder Decoder;
  EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const std::set<neverd::va_t> FunctionEntries{FunctionVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const neverd::LowFunc Func =
      Builder.build(Image, Decoder, FunctionVA, "coff_cold_case_switch");
  return Func.JumpTables.empty() ? std::vector<neverd::va_t>{}
                                 : Func.JumpTables.front().Targets;
}
} // namespace

TEST_F(JTE_X86_64, ColdCaseOfAFramelessLeafNeedsNoUnwindRecord) {
  // PipIsProblemReadonly: a leaf that moves no stack pointer needs no unwind
  // record anywhere, so its cold switch arm has none.  A function with a
  // frame would need a chained record there; without one the far code is
  // not its own.
  constexpr neverd::va_t ColdVA = 0x140201000;
  const std::vector<neverd::va_t> Leaf =
      recoverColdCaseSwitch(1, ColdTargetOwner::FramelessLeaf);
  ASSERT_EQ(Leaf.size(), 6u);
  EXPECT_EQ(Leaf[1], ColdVA);
  for (ColdTargetOwner Owner :
       {ColdTargetOwner::None, ColdTargetOwner::FramedLeaf}) {
    const std::vector<neverd::va_t> Targets = recoverColdCaseSwitch(1, Owner);
    EXPECT_EQ(std::count(Targets.begin(), Targets.end(), ColdVA), 0);
  }
}

TEST_F(JTE_X86_64, ColdFirstCaseKeepsTheFunctionsOwnCases) {
  // SeSetAuditParameter: the first case lives in a chained fragment 2 MiB
  // away.  The other cases are near the function's entry, which bounds
  // their distance; measured from the first case they looked out of range
  // and cut the table to one entry.
  constexpr neverd::va_t ColdVA = 0x140201000;
  const std::vector<neverd::va_t> Targets =
      recoverColdCaseSwitch(0, ColdTargetOwner::ChainedFragment);
  ASSERT_EQ(Targets.size(), 6u);
  EXPECT_EQ(Targets[0], ColdVA);
  EXPECT_EQ(Targets[1], 0x140001032u);
}

TEST_F(JTE_X86_64, LongFunctionKeepsItsGuardAliasBudget) {
  // NtSetInformationProcess: a guarded RVA switch placed after much other
  // code of its function.  The guard alias search rescanned every
  // instruction before each guard for predicated selects and ran out of
  // evidence work, turning the dispatch into a tail call.
  constexpr neverd::va_t ImageBase = 0x140000000;
  constexpr neverd::va_t FunctionVA = ImageBase + 0x1000;
  constexpr size_t Filler = 2000;
  std::vector<uint8_t> Code;
  auto AppendU32 = [&](uint32_t Value) {
    for (unsigned Byte = 0; Byte < sizeof(Value); ++Byte)
      Code.push_back(static_cast<uint8_t>(Value >> (Byte * 8)));
  };
  auto PatchRel32 = [&](size_t At, size_t Target) {
    const uint32_t Rel = static_cast<uint32_t>(Target - (At + 4));
    for (unsigned Byte = 0; Byte < sizeof(Rel); ++Byte)
      Code[At + Byte] = static_cast<uint8_t>(Rel >> (Byte * 8));
  };
  Code.push_back(0xe9); // jmp start, over a path that never dispatches
  const size_t SkipFiller = Code.size();
  AppendU32(0);
  const size_t FillerStart = Code.size();
  for (size_t I = 0; I < Filler; ++I)
    Code.insert(Code.end(), {0x83, 0xc0, 0x01}); // add eax, 1
  Code.push_back(0xc3);
  const size_t Start = Code.size();
  PatchRel32(SkipFiller, Start);
  Code.insert(Code.end(), {0x85, 0xd2, 0x0f, 0x84}); // test edx; je filler
  Code.resize(Code.size() + 4);
  PatchRel32(Code.size() - 4, FillerStart);
  Code.insert(Code.end(), {0x45, 0x85, 0xc9, 0x0f, 0x85}); // test r9d; jne exit
  const size_t ExitBranch = Code.size();
  AppendU32(0);
  Code.insert(Code.end(), {0x89, 0xc9,       // mov ecx, ecx
                           0x83, 0xf9, 0x05, // cmp ecx, 5
                           0x0f, 0x87});     // ja default
  const size_t DefaultBranch = Code.size();
  AppendU32(0);
  Code.insert(Code.end(), {0x48, 0x8d, 0x15}); // lea rdx, image base
  AppendU32(static_cast<uint32_t>(
      static_cast<int64_t>(ImageBase) -
      static_cast<int64_t>(FunctionVA + Code.size() + 4)));
  Code.insert(Code.end(), {0x8b, 0x8c, 0x8a}); // mov ecx, [rdx+rcx*4+table]
  const size_t TableSlot = Code.size();
  AppendU32(0);
  Code.insert(Code.end(), {0x48, 0x01, 0xd1, // add rcx, rdx
                           0xff, 0xe1});     // jmp rcx
  std::vector<neverd::va_t> Expected;
  for (int Case = 0; Case < 6; ++Case) {
    Expected.push_back(FunctionVA + Code.size());
    Code.insert(Code.end(), {0xc3, 0xcc});
  }
  const size_t Default = Code.size();
  Code.insert(Code.end(), {0xc3, 0xcc, 0xcc, 0xcc});
  PatchRel32(DefaultBranch, Default);
  PatchRel32(ExitBranch, Default);
  const size_t Table = Code.size();
  for (neverd::va_t Target : Expected)
    AppendU32(static_cast<uint32_t>(Target - ImageBase));
  const uint32_t TableRVA =
      static_cast<uint32_t>(FunctionVA + Table - ImageBase);
  for (unsigned Byte = 0; Byte < sizeof(TableRVA); ++Byte)
    Code[TableSlot + Byte] = static_cast<uint8_t>(TableRVA >> (Byte * 8));

  neverd::BinaryImage Image;
  Image.Arch = neverd::Arch::X64;
  Image.Bits = neverd::Bitness::Bits64;
  Image.Format = neverd::BinaryFormat::COFF;
  Image.Base = ImageBase;
  Image.Entry = FunctionVA;
  neverd::Segment Text;
  Text.Name = ".text";
  Text.VA = FunctionVA;
  Text.Size = Text.FileSz = Code.size();
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Text.Data = Code;
  Image.Segments.push_back(std::move(Text));
  neverd::Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = FunctionVA;
  TextSection.Size = Code.size();
  TextSection.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Image.Sections.push_back(std::move(TextSection));
  neverd::Symbol Function =
      neverd::Symbol::makeFunc(FunctionVA, static_cast<uint64_t>(Table));
  Function.Name = "long_rva_switch";
  Image.Symbols.push_back(std::move(Function));
  Image.KnownCodeRanges.emplace_back(FunctionVA, FunctionVA + Table);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const std::set<neverd::va_t> FunctionEntries{FunctionVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const neverd::LowFunc Func =
      Builder.build(Image, Decoder, FunctionVA, "long_rva_switch");
  ASSERT_EQ(Func.JumpTables.size(), 1u);
  EXPECT_EQ(Func.JumpTables.front().Targets, Expected);
  EXPECT_FALSE(lowFunctionHasOpcode(Func, neverd::NdOp::INDIR_CALL));
}

namespace {
/// A one-function COFF x64 image whose text starts at the function.
neverd::BinaryImage makeCOFFFunctionImage(neverd::va_t FunctionVA,
                                          const std::vector<uint8_t> &Code) {
  neverd::BinaryImage Image;
  Image.Arch = neverd::Arch::X64;
  Image.Bits = neverd::Bitness::Bits64;
  Image.Format = neverd::BinaryFormat::COFF;
  Image.Base = 0x140000000;
  Image.Entry = FunctionVA;
  neverd::Segment Text;
  Text.Name = ".text";
  Text.VA = FunctionVA;
  Text.Size = Text.FileSz = Code.size();
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Text.Data = Code;
  Image.Segments.push_back(std::move(Text));
  neverd::Section TextSection;
  TextSection.Name = ".text";
  TextSection.VA = FunctionVA;
  TextSection.Size = Code.size();
  TextSection.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  Image.Sections.push_back(std::move(TextSection));
  Image.Symbols.push_back(neverd::Symbol::makeFunc(FunctionVA, Code.size()));
  Image.KnownCodeRanges.emplace_back(FunctionVA, FunctionVA + Code.size());
  return Image;
}

std::optional<neverd::JumpTable> recoverOnlyJumpTable(neverd::BinaryImage Image,
                                                      neverd::va_t FunctionVA) {
  neverd::Decoder Decoder;
  EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const std::set<neverd::va_t> FunctionEntries{FunctionVA};
  Builder.setKnownFuncEntries(&FunctionEntries);
  const neverd::LowFunc Func =
      Builder.build(Image, Decoder, FunctionVA, "coff_rva_switch");
  if (Func.JumpTables.size() != 1 ||
      lowFunctionHasOpcode(Func, neverd::NdOp::INDIR_CALL))
    return std::nullopt;
  return Func.JumpTables.front();
}

/// Little-endian helpers for hand-assembled switch fixtures.
struct CodeWriter {
  std::vector<uint8_t> Bytes;
  void put(std::initializer_list<uint8_t> List) {
    Bytes.insert(Bytes.end(), List);
  }
  size_t u32(uint32_t Value) {
    const size_t At = Bytes.size();
    for (unsigned Byte = 0; Byte < sizeof(Value); ++Byte)
      Bytes.push_back(static_cast<uint8_t>(Value >> (Byte * 8)));
    return At;
  }
  void patch32(size_t At, uint32_t Value) {
    for (unsigned Byte = 0; Byte < sizeof(Value); ++Byte)
      Bytes[At + Byte] = static_cast<uint8_t>(Value >> (Byte * 8));
  }
  /// rel32 of a branch whose displacement ends at \p At + 4.
  void branchTo(size_t At, size_t Target) {
    patch32(At, static_cast<uint32_t>(Target - (At + 4)));
  }
};
} // namespace

TEST_F(JTE_X86_64, ImageBaseFromAnEarlierBlockAnchorsTheTable) {
  // KiIpiProcessRequests keeps the image base in r11 from before an earlier
  // branch; the dispatch adds that register to the RVA it loads.  With no
  // definition in the dispatch block the anchor read as the table address,
  // the target-role proof failed, and the dispatch became a tail call.
  constexpr neverd::va_t ImageBase = 0x140000000;
  constexpr neverd::va_t FunctionVA = ImageBase + 0x1000;
  CodeWriter W;
  W.put({0x4c, 0x8d, 0x1d}); // lea r11, image base
  W.u32(static_cast<uint32_t>(static_cast<int64_t>(ImageBase) -
                              static_cast<int64_t>(FunctionVA + 7)));
  W.put({0x85, 0xd2, 0x0f, 0x84}); // test edx; je exit
  const size_t ToExit = W.u32(0);
  W.put({0x89, 0xc9,       // mov ecx, ecx
         0x83, 0xf9, 0x05, // cmp ecx, 5
         0x0f, 0x87});     // ja exit
  const size_t ToDefault = W.u32(0);
  W.put({0x41, 0x8b, 0x8c, 0x8b}); // mov ecx, [r11+rcx*4+table]
  const size_t TableSlot = W.u32(0);
  W.put({0x4c, 0x01, 0xd9, // add rcx, r11
         0xff, 0xe1});     // jmp rcx
  std::vector<neverd::va_t> Expected;
  for (int Case = 0; Case < 6; ++Case) {
    Expected.push_back(FunctionVA + W.Bytes.size());
    W.put({0xc3, 0xcc});
  }
  const size_t Exit = W.Bytes.size();
  W.put({0xc3, 0xcc, 0xcc, 0xcc});
  W.branchTo(ToExit, Exit);
  W.branchTo(ToDefault, Exit);
  W.patch32(TableSlot,
            static_cast<uint32_t>(FunctionVA + W.Bytes.size() - ImageBase));
  for (neverd::va_t Target : Expected)
    W.u32(static_cast<uint32_t>(Target - ImageBase));

  const auto Table = recoverOnlyJumpTable(
      makeCOFFFunctionImage(FunctionVA, W.Bytes), FunctionVA);
  ASSERT_TRUE(Table.has_value());
  EXPECT_TRUE(Table->IsPEImageRelativeRVA);
  EXPECT_EQ(Table->TargetBase, ImageBase);
  EXPECT_EQ(Table->Targets, Expected);
}

TEST_F(JTE_X86_64, NullImageRelativeSlotIsADontCareCase) {
  // KiIpiProcessRequests again: `cmp esi, 4; je` sends one selector value
  // elsewhere before `lea eax, [rsi-1]` indexes the table, and MSVC writes a
  // zero RVA for that impossible slot.  The slot names the image header, not
  // code; it is skipped, and the other targets keep their real case values.
  constexpr neverd::va_t ImageBase = 0x140000000;
  constexpr neverd::va_t FunctionVA = ImageBase + 0x1000;
  CodeWriter W;
  W.put({0x89, 0xd6,       // mov esi, edx
         0x83, 0xfe, 0x04, // cmp esi, 4
         0x0f, 0x84});     // je exit
  const size_t ToExit = W.u32(0);
  W.put({0x8d, 0x46, 0xff, // lea eax, [rsi-1]
         0x83, 0xf8, 0x06, // cmp eax, 6
         0x0f, 0x87});     // ja exit
  const size_t ToDefault = W.u32(0);
  W.put({0x48, 0x8d, 0x15}); // lea rdx, image base
  W.u32(static_cast<uint32_t>(
      static_cast<int64_t>(ImageBase) -
      static_cast<int64_t>(FunctionVA + W.Bytes.size() + 4)));
  W.put({0x8b, 0x8c, 0x82}); // mov ecx, [rdx+rax*4+table]
  const size_t TableSlot = W.u32(0);
  W.put({0x48, 0x01, 0xd1, // add rcx, rdx
         0xff, 0xe1});     // jmp rcx
  std::vector<neverd::va_t> Slots;
  for (int Case = 0; Case < 7; ++Case) {
    Slots.push_back(FunctionVA + W.Bytes.size());
    W.put({0xc3, 0xcc});
  }
  const size_t Exit = W.Bytes.size();
  W.put({0xc3, 0xcc, 0xcc, 0xcc});
  W.branchTo(ToExit, Exit);
  W.branchTo(ToDefault, Exit);
  W.patch32(TableSlot,
            static_cast<uint32_t>(FunctionVA + W.Bytes.size() - ImageBase));
  for (int Case = 0; Case < 7; ++Case)
    W.u32(Case == 3 ? 0 : static_cast<uint32_t>(Slots[Case] - ImageBase));

  const auto Table = recoverOnlyJumpTable(
      makeCOFFFunctionImage(FunctionVA, W.Bytes), FunctionVA);
  ASSERT_TRUE(Table.has_value());
  const std::vector<neverd::va_t> Expected{Slots[0], Slots[1], Slots[2],
                                           Slots[4], Slots[5], Slots[6]};
  EXPECT_EQ(Table->Targets, Expected);
  EXPECT_EQ(Table->CaseLabels, (std::vector<int64_t>{0, 1, 2, 4, 5, 6}));
}

TEST_F(JTE_X86_64, AllStagesSucceed) { verifyAllStages(jteX64Obj()); }

TEST_F(JTE_X86_64, LowIRHasBranchInd) {
  auto R = liftToLowIR(jteX64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(R.contains("INDIR_BR")) << "Expected INDIR_BR for jump tables";
}

TEST_F(JTE_X86_64, MultipleSwitchFunctions) {
  auto R = liftToLowIR(jteX64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  int FuncCount = 0;
  std::string::size_type Pos = 0;
  while ((Pos = R.out.find("func ", Pos)) != std::string::npos) {
    ++FuncCount;
    ++Pos;
  }
  EXPECT_GE(FuncCount, 4) << "Expected at least 4 functions";
}

TEST_F(JTE_X86_64, HighIRHasControlFlow) {
  auto R = liftToHighIR(jteX64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  bool HasControl = R.out.find("switch") != std::string::npos ||
                    R.out.find("case ") != std::string::npos ||
                    R.out.find("if") != std::string::npos ||
                    R.out.find("return") != std::string::npos;
  EXPECT_TRUE(HasControl) << "Expected control flow in HighIR";
}

TEST_F(JTE_X86_64, LLVMIRNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(jteX64Obj());
}

TEST_F(JTE_X86_64, NoConstantTrueBranches) {
  verifyNoConstantTrueBranch(jteX64Obj());
}

TEST_F(JTE_X86_64, DecompileSucceeds) {
  auto R = decompileToHighC(jteX64Obj());
  ASSERT_EQ(R.exitCode, 0) << "Decompile failed: " << R.err;
  auto CFile = tmpFile("decompiled_high.c");
  ASSERT_TRUE(fs::exists(CFile));
  EXPECT_GT(fs::file_size(CFile), 50u) << "Decompiled C too small";
}

TEST_F(JTE_X86_64, Medium32Entries) {
  auto R = liftToLowIR(jteX64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(R.contains("jt_medium_32") || R.contains("func "))
      << "Expected the 32-entry function to be lifted";
}

// A switch whose lowest case label is negative is lowered by normalizing the
// variable to a zero-based table index; recovery must present the source
// variable with the true negative case labels rather than the 0-based index.
TEST_F(JTE_X86_64, NegativeCaseLabelsRecovered) {
  auto R = decompileToHighC(jteX64Obj());
  ASSERT_EQ(R.exitCode, 0) << "Decompile failed: " << R.err;
  std::ifstream IFS(tmpFile("decompiled_high.c"));
  ASSERT_TRUE(IFS) << "C output file not created";
  std::ostringstream SS;
  SS << IFS.rdbuf();
  std::string C = SS.str();
  // The negative-base dispatch must yield the source labels (-6..3), not the
  // normalized 0-based index.
  EXPECT_NE(C.find("case -6:"), std::string::npos)
      << "Expected negative case label -6 from jt_neg_dispatch";
  EXPECT_NE(C.find("case -1:"), std::string::npos)
      << "Expected negative case label -1 from jt_neg_dispatch";
}

static fs::path inclusivePostLoadClobberObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_inclusive_postload_clobber.o";
}

static fs::path inclusivePreLoadAliasObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_inclusive_preload_alias.o";
}

static fs::path inclusivePostLoadUnrelatedObj() {
  return fs::path(TEST_OBJ_DIR) /
         "test_jumptable_inclusive_postload_unrelated.o";
}

static fs::path inclusivePreLoadReuseObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_inclusive_preload_reuse.o";
}

static fs::path identityCfgLaneObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_identity_cfg_lane.o";
}

static fs::path moduloDomainObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_modulo_domain.o";
}

static fs::path relativeIdentityObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_relative_identity.o";
}

static fs::path moduloDeadProducerObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_modulo_dead_producer.o";
}

static fs::path rawRelativeDomainObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_raw_relative_domain.o";
}

static fs::path lostPublishedX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_lost_published.o";
}

static fs::path targetOwnershipX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_target_ownership.o";
}

static fs::path maskEqualBoundObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_mask_equal_bound.o";
}

static fs::path moduleAddressOwnerInductionObj() {
  return fs::path(TEST_OBJ_DIR) / "test_module_address_owner_induction.o";
}

static fs::path moduleReadOnlyTableWriterObj() {
  return fs::path(TEST_OBJ_DIR) / "test_module_readonly_table_writer.o";
}

static fs::path selectorOccurrenceX64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_selector_occurrence.o";
}

static fs::path fieldReloadObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_field_reload.o";
}

static std::string lowFunctionBody(const std::string &Low,
                                   const std::string &Name);

TEST_F(JTE_X86_64, PreScaledSelectorUsesExactPreLoadOccurrence) {
  auto Low = liftToLowIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_selector_prescaled_postload_reuse");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("INDIR_BR"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("0x17D4"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("0x17D7"), std::string::npos) << LowBody;

  auto LLVM = liftToLLVMIRUnopt(selectorOccurrenceX64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_selector_prescaled_postload_reuse");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  const auto Condition = llvmSwitchConditionToken(LLVMBody);
  ASSERT_TRUE(Condition) << LLVMBody;
  EXPECT_TRUE(llvmSSAValueDependsOn(LLVMBody, *Condition, "%arg0"))
      << "switch condition " << *Condition
      << " must depend on the pre-LOAD table index\n"
      << LLVMBody;
  EXPECT_FALSE(llvmSSAValueDependsOn(LLVMBody, *Condition, "%arg1"))
      << "switch condition " << *Condition
      << " must not use the post-LOAD R10 lifetime\n"
      << LLVMBody;

  auto High = liftToHighIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_selector_prescaled_postload_reuse");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  const std::string::size_type Switch = HighBody.find("switch ");
  ASSERT_NE(Switch, std::string::npos) << HighBody;
  const std::string::size_type SwitchEnd = HighBody.find('\n', Switch);
  const std::string SwitchLine = HighBody.substr(Switch, SwitchEnd - Switch);
  EXPECT_NE(SwitchLine.find("arg0"), std::string::npos) << HighBody;
  EXPECT_EQ(SwitchLine.find("arg1"), std::string::npos) << HighBody;
}

TEST_F(JTE_X86_64, MaskedSelectorKeepsTheExactPostAndValue) {
  auto Low = liftToLowIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_selector_masked_same_reg");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("INDIR_BR"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("0x1838"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("0x183F"), std::string::npos) << LowBody;

  auto LLVM = liftToLLVMIRUnopt(selectorOccurrenceX64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_selector_masked_same_reg");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  const auto Condition = llvmSwitchConditionToken(LLVMBody);
  ASSERT_TRUE(Condition) << LLVMBody;
  EXPECT_TRUE(
      llvmSSAValueDependencyContains(LLVMBody, *Condition, " = and i", ", 7"))
      << "x=8 must be masked to selector 0 before the switch\n"
      << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 0)) << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 7)) << LLVMBody;

  auto High = liftToHighIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_selector_masked_same_reg");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  const std::string::size_type Switch = HighBody.find("switch ");
  ASSERT_NE(Switch, std::string::npos) << HighBody;
  const std::string::size_type SwitchEnd = HighBody.find('\n', Switch);
  const std::string SwitchLine = HighBody.substr(Switch, SwitchEnd - Switch);
  EXPECT_NE(SwitchLine.find("arg0 & 7"), std::string::npos) << HighBody;
  const auto CaseZero = HighBody.find("case 0:");
  ASSERT_NE(CaseZero, std::string::npos) << HighBody;
  auto Return = llvm::StringRef(HighBody).drop_front(CaseZero + 7).ltrim();
  ASSERT_TRUE(Return.consume_front("return ")) << HighBody;
  // Ordinary return lowering can omit a redundant widening cast on this
  // positive constant. Check the routed value independently of that spelling.
  Return.consume_front("(i64)");
  uint64_t Value = 0;
  ASSERT_FALSE(Return.take_front(Return.find(';')).getAsInteger(0, Value))
      << HighBody;
  EXPECT_EQ(Value, 0x1838U) << "x=8 must route through mask value 0 to case0\n"
                            << HighBody;
}

TEST_F(JTE_X86_64, TwoTableSelectorUsesExactCompositeOccurrences) {
  auto Low = liftToLowIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_selector_twotable_relay");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("INDIR_BR"), std::string::npos) << LowBody;

  auto LLVM = liftToLLVMIRUnopt(selectorOccurrenceX64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_selector_twotable_relay");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  const auto Condition = llvmSwitchConditionToken(LLVMBody);
  ASSERT_TRUE(Condition) << LLVMBody;
  EXPECT_TRUE(llvmSSAValueDependsOn(LLVMBody, *Condition, "%arg0"))
      << "the merged selector must retain the pre-LOAD byte index\n"
      << LLVMBody;
  EXPECT_TRUE(llvmSSAValueDependsOn(LLVMBody, *Condition, "%arg1"))
      << "the merged selector must retain the exact table-select condition\n"
      << LLVMBody;
  EXPECT_FALSE(llvmSSAValueDependsOn(LLVMBody, *Condition, "%arg2"))
      << "the post-LOAD R10 lifetime is not the selector\n"
      << LLVMBody;
  EXPECT_NE(LLVMBody.find("i64 0, label"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("i64 24, label"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("i64 32, label"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("i64 56, label"), std::string::npos) << LLVMBody;

  auto High = liftToHighIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_selector_twotable_relay");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  const std::string::size_type Switch = HighBody.find("switch ");
  ASSERT_NE(Switch, std::string::npos) << HighBody;
  const std::string::size_type SwitchEnd = HighBody.find('\n', Switch);
  const std::string SwitchLine = HighBody.substr(Switch, SwitchEnd - Switch);
  EXPECT_NE(SwitchLine.find("arg0"), std::string::npos) << HighBody;
  EXPECT_NE(SwitchLine.find("arg1"), std::string::npos) << HighBody;
  EXPECT_EQ(SwitchLine.find("arg2"), std::string::npos) << HighBody;
  EXPECT_NE(HighBody.find("case 0:"), std::string::npos) << HighBody;
  EXPECT_NE(HighBody.find("case 32:"), std::string::npos) << HighBody;
}

// An earlier two-table dispatch whose LOAD is its jump's memory operand claims
// only that jump: the later switch of the same function dispatches on its own
// index.
TEST_F(JTE_X86_64, TwoTableSelectorClaimsOnlyItsOwnLoad) {
  auto High = liftToHighIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string Body =
      lowFunctionBody(High.out, "jt_selector_twotable_then_switch");
  ASSERT_FALSE(Body.empty()) << High.out;
  // The merged selector's cases are byte offsets of both tables.
  EXPECT_NE(Body.find("case 32:"), std::string::npos) << Body;
  // The later switch's cases are its own index values.
  EXPECT_NE(Body.find("case 1:"), std::string::npos) << Body;
  EXPECT_NE(Body.find("case 3:"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("goto 0xFFFFFFFFFFFFFFFF"), std::string::npos) << Body;

  // Only a dataflow proof could show that a register-carried LOAD never
  // reaches the later branch; a target proof's refusal does not. The claim
  // stays, and the later switch stays unresolved.
  const std::string Carried =
      lowFunctionBody(High.out, "jt_selector_twotable_register_then_switch");
  ASSERT_FALSE(Carried.empty()) << High.out;
  EXPECT_NE(Carried.find("case 32:"), std::string::npos) << Carried;
  EXPECT_EQ(Carried.find("case 1:"), std::string::npos) << Carried;
  EXPECT_NE(Carried.find("goto 0xFFFFFFFFFFFFFFFF"), std::string::npos)
      << Carried;
}

TEST_F(JTE_X86_64, TwoTableSelectorSharesCandidateGraphBudget) {
  auto ImageOrErr = neverd::loadBinary(selectorOccurrenceX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_selector_twotable_match_budget");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 8u);
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, TwoTableLinearCopiesUseTheSharedWorkBudget) {
  auto ImageOrErr = neverd::loadBinary(selectorOccurrenceX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  for (const char *Name : {"jt_selector_twotable_address_copies",
                           "jt_selector_twotable_base_copies"}) {
    SCOPED_TRACE(Name);
    const auto *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(Image, Decoder, Function->Addr, Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_EQ(Low.JumpTables.front().Targets.size(), 8u);
    EXPECT_EQ(Low.JumpTables.front().CaseLabels,
              (std::vector<int64_t>{0, 8, 16, 24, 32, 40, 48, 56}));
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));

    neverd::CFGBuilder ExhaustedBuilder;
    ExhaustedBuilder.setMaskFixedPointEvidenceBudgetForTesting(0);
    const auto Exhausted =
        ExhaustedBuilder.build(Image, Decoder, Function->Addr, Name);
    EXPECT_TRUE(Exhausted.JumpTables.empty());
    EXPECT_TRUE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_BR));
    EXPECT_FALSE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_CALL));
    EXPECT_FALSE(Exhausted.UnsafeIndirectBranchAddresses.empty());
  }

  const auto *Clobbered =
      Image.findSymbol("jt_selector_twotable_address_clobber");
  ASSERT_NE(Clobbered, nullptr);
  neverd::CFGBuilder ClobberedBuilder;
  const auto ClobberedLow =
      ClobberedBuilder.build(Image, Decoder, Clobbered->Addr, Clobbered->Name);
  EXPECT_TRUE(ClobberedLow.JumpTables.empty());
}

TEST_F(JTE_X86_64, TwoTableLinearCopiesExecuteTheOriginalSelection) {
  for (const char *Name : {"jt_selector_twotable_address_copies",
                           "jt_selector_twotable_base_copies"}) {
    for (unsigned Route : {0u, 1u, 2u}) {
      SCOPED_TRACE(std::string(Name) + ":" + std::to_string(Route));
      const auto File = tmpFile("copy-selection.c");
      std::vector<std::string> Args = {
          "decompile", selectorOccurrenceX64Obj().string(),
          "--func",    Name,
          "-o",        File.string()};
      if (Route != 0)
        Args.push_back("--llvm");
      if (Route == 2)
        Args.push_back("--no-opt");
      const auto Recovered = exec(ndBin(), Args);
      ASSERT_TRUE(Recovered.ok()) << Recovered.err;
      std::ifstream Input(File);
      const std::string Source((std::istreambuf_iterator<char>(Input)), {});
      ASSERT_EQ(Source.find("unresolved indirect branch"), std::string::npos);
      std::ofstream Out(File, std::ios::app);
      Out << "\nint main(void) {\n"
             "const uint32_t selectors[] = {0, 1, 2, UINT32_MAX};\n"
             "for (uint32_t x = 0; x < 256; ++x)\n"
             "for (unsigned c = 0; c < 4; ++c)\n"
             "if ("
          << Name
          << "(x, selectors[c]) != "
             "((selectors[c] ? 7200 : 7100) + (x & 3))) return 1;\n"
             "return 0; }\n";
      Out.close();
      for (const char *Optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(Optimization);
        const auto Exe = tmpFile(std::string("copy-selection") +
                                 neverd::test::executableSuffix());
        const auto Built = exec(
            NEVERD_TEST_CLANG,
            {"-std=c11", Optimization, "-fsanitize=undefined",
             "-fsanitize-trap=undefined", File.string(), "-o", Exe.string()});
        ASSERT_TRUE(Built.ok()) << Built.err;
        const auto Run = exec(Exe.string(), {});
        EXPECT_TRUE(Run.ok()) << Run.err;
      }
    }
  }
}

TEST_F(JTE_X86_64, TwoTableSelectorBudgetExhaustionFailsClosed) {
  auto ImageOrErr = neverd::loadBinary(selectorOccurrenceX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_selector_twotable_match_budget");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  Builder.setMaskFixedPointEvidenceBudgetForTesting(size_t{1} << 20);
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 1u);
  EXPECT_TRUE(Low.EverPublishedJumpTableBranchAddresses.empty());
}

TEST_F(JTE_X86_64, TwoTableSelectorQuasiCopyLimitFailsClosed) {
  auto ImageOrErr = neverd::loadBinary(selectorOccurrenceX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_selector_twotable_callback_budget");
  const neverd::Symbol *CallbackControl =
      Image.findSymbol("jt_selector_single_callback_budget_control");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(CallbackControl, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 1u);
  EXPECT_TRUE(Low.EverPublishedJumpTableBranchAddresses.empty());

  neverd::CFGBuilder CallbackBuilder;
  const neverd::LowFunc CallbackLow = CallbackBuilder.build(
      Image, Decoder, CallbackControl->Addr, CallbackControl->Name);
  EXPECT_TRUE(CallbackLow.JumpTables.empty());
  EXPECT_FALSE(lowFunctionHasOpcode(CallbackLow, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(lowFunctionHasOpcode(CallbackLow, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(CallbackLow.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64,
       TwoMappedLoadsWithoutRelocationIdentityRemainCallbackEvidence) {
  auto ImageOrErr = neverd::loadBinary(selectorOccurrenceX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_selector_twotable_raw_callback_control");
  const neverd::Symbol *Branch =
      Image.findSymbol("jt_selector_twotable_raw_callback_branch");
  const neverd::Symbol *Inner =
      Image.findSymbol("jt_selector_twotable_raw_inner");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Branch, nullptr);
  ASSERT_NE(Inner, nullptr);
  ASSERT_EQ(Inner->Size, 16u);
  for (neverd::va_t Slot : {Inner->Addr, Inner->Addr + 8}) {
    EXPECT_FALSE(Image.CodePtrRelocSlots.count(Slot));
    EXPECT_FALSE(Image.RelCodeRelocSlots.count(Slot));
  }

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  auto HasOpcodeAt = [](const neverd::LowFunc &Low, neverd::va_t Addr,
                        neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  auto BuildWithBudget = [&](size_t Budget) {
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Exhausted = BuildWithBudget(0);
  EXPECT_TRUE(Exhausted.JumpTables.empty());
  EXPECT_TRUE(HasOpcodeAt(Exhausted, Branch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(Exhausted, Branch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Exhausted.UnsafeIndirectBranchAddresses.count(Branch->Addr));

  // This bounded account completes the no-relocation semantic rejection with
  // headroom.  Once that rejection is known, the earlier mapped loads must not
  // leave behind a composite-shape marker that suppresses callback lowering.
  const neverd::LowFunc Completed = BuildWithBudget(size_t{6} << 20);
  EXPECT_TRUE(Completed.JumpTables.empty());
  EXPECT_FALSE(HasOpcodeAt(Completed, Branch->Addr, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(HasOpcodeAt(Completed, Branch->Addr, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(Completed.UnsafeIndirectBranchAddresses.count(Branch->Addr));
}

TEST_F(JTE_X86_64,
       ClampedTwoTableQuasiCopyLimitFailsClosedAfterPhysicalIdentity) {
  auto ImageOrErr = neverd::loadBinary(selectorOccurrenceX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_selector_clamped_depth_limit");
  const neverd::Symbol *Branch =
      Image.findSymbol("jt_selector_clamped_depth_branch");
  const neverd::Symbol *Inner =
      Image.findSymbol("jt_selector_clamped_depth_inner");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Branch, nullptr);
  ASSERT_NE(Inner, nullptr);
  ASSERT_EQ(Inner->Size, 16u);
  ASSERT_TRUE(Image.CodePtrRelocSlots.count(Inner->Addr));
  ASSERT_TRUE(Image.CodePtrRelocSlots.count(Inner->Addr + 8));

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  auto HasOpcodeAt = [&](neverd::NdOp Opcode) {
    for (const neverd::LowBlock &Block : Low.Blocks)
      for (const neverd::LowOp &Op : Block.Ops)
        if (Op.Addr == Branch->Addr && Op.Opcode == Opcode)
          return true;
    return false;
  };
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(HasOpcodeAt(neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(HasOpcodeAt(neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.count(Branch->Addr));
  EXPECT_TRUE(Low.EverPublishedJumpTableBranchAddresses.empty());
}

TEST_F(JTE_X86_64, TwoTableDiamondNeedsAnEdgeMergedSelectorPlan) {
  auto Low = liftToLowIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_selector_twotable_diamond");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("INDIR_BR"), std::string::npos) << LowBody;

  auto LLVM = liftToLLVMIRUnopt(selectorOccurrenceX64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_selector_twotable_diamond");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("llvm.trap"), std::string::npos) << LLVMBody;

  auto High = liftToHighIR(selectorOccurrenceX64Obj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_selector_twotable_diamond");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(HighBody.find("switch "), std::string::npos) << HighBody;
}

static std::string lowFunctionBody(const std::string &Low,
                                   const std::string &Name) {
  const std::string Prefix = "func " + Name + " ";
  std::string::size_type Begin = Low.find(Prefix);
  if (Begin == std::string::npos)
    return {};
  std::string::size_type End = Low.find("\nfunc ", Begin + Prefix.size());
  return End == std::string::npos ? Low.substr(Begin)
                                  : Low.substr(Begin, End - Begin);
}

static void
expectIndirectDispatchHasNoStaticSuccessors(const std::string &Body) {
  std::string::size_type Indirect = Body.find("INDIR_CALL");
  if (Indirect == std::string::npos)
    Indirect = Body.find("INDIR_BR");
  ASSERT_NE(Indirect, std::string::npos) << Body;
  const std::string::size_type Block = Body.rfind("\n  block ", Indirect);
  ASSERT_NE(Block, std::string::npos) << Body;
  const std::string::size_type HeaderEnd = Body.find('\n', Block + 1);
  ASSERT_NE(HeaderEnd, std::string::npos) << Body;
  const std::string Header = Body.substr(Block, HeaderEnd - Block);
  if (Header.find("succs=[]") != std::string::npos)
    return;
  // Successors no table proved: the dump lists the jump as a dispatch by
  // value, which goes to the label its target names and traps on any other.
  const std::string::size_type Address = Body.rfind("[0x", Indirect);
  ASSERT_NE(Address, std::string::npos) << Body;
  const std::string::size_type AddressEnd = Body.find('.', Address);
  ASSERT_NE(AddressEnd, std::string::npos) << Body;
  const std::string ByValue =
      "dispatch-by-value: " +
      Body.substr(Address + 1, AddressEnd - Address - 1) + " ";
  EXPECT_NE(Body.find(ByValue), std::string::npos) << Header << '\n' << Body;
}

/// Whether the LowIR text \p Body dispatches by value: a jump no table was
/// proved for, through a table of its own code, goes to the labels the
/// table's slots name and traps on every other value.  A proved table
/// leaves no such dispatch for its jump.
static void expectDispatchByValue(const std::string &Body) {
  EXPECT_NE(Body.find("dispatch-by-value: "), std::string::npos) << Body;
}

#define JUMP_TABLE_ENTRY_OBSERVATION_TEXT(Name, Text)                          \
  static constexpr char Name[] = Text;
#define JUMP_TABLE_ENTRY_OBSERVATION_VALUE(Type, Name, Value)                  \
  static constexpr Type Name = Value;
#include "JumpTableEntryObservation.def"

static void expectSwitchNotOnLoadedEntry(const std::string &Body,
                                         const std::string &EntryType) {
  const std::array<std::string, 2> LoadNeedles{"= load " + EntryType,
                                               kOriginalTableLoadTruncation};
  for (const std::string &LoadNeedle : LoadNeedles)
    for (std::string::size_type Load = Body.find(LoadNeedle);
         Load != std::string::npos; Load = Body.find(LoadNeedle, Load + 1)) {
      if (LoadNeedle == kOriginalTableLoadTruncation) {
        const auto Source = Load + LoadNeedle.size();
        const auto End = Body.find(kOriginalTableLoadResultType, Source);
        const auto LineEnd = Body.find('\n', Load);
        if (End == std::string::npos || End >= LineEnd ||
            Body.compare(End, LineEnd - End,
                         std::string(kOriginalTableLoadResultType) + EntryType))
          continue;
        const auto Definition = Body.find(Body.substr(Source, End - Source) +
                                          kOriginalTableLoadDefinition);
        if (Definition == std::string::npos || Definition >= Load)
          continue;
        const auto Marker = Body.find(kOriginalTableLoadMarker, Definition);
        if (Marker == std::string::npos ||
            Marker >= Body.find('\n', Definition))
          continue;
      }
      std::string::size_type LoadLine = Body.rfind('\n', Load);
      LoadLine = LoadLine == std::string::npos ? 0 : LoadLine + 1;
      LoadLine = Body.find('%', LoadLine);
      if (LoadLine == std::string::npos)
        continue;
      std::string::size_type LoadNameEnd = Body.find(' ', LoadLine);
      if (LoadNameEnd == std::string::npos)
        continue;
      const std::string LoadName =
          Body.substr(LoadLine, LoadNameEnd - LoadLine);

      const std::string ExtendNeedle = "= zext " + EntryType + " " + LoadName;
      std::string::size_type Extend = Body.find(ExtendNeedle, Load);
      if (Extend == std::string::npos)
        continue;
      std::string::size_type ExtendLine = Body.rfind('\n', Extend);
      ExtendLine = ExtendLine == std::string::npos ? 0 : ExtendLine + 1;
      ExtendLine = Body.find('%', ExtendLine);
      if (ExtendLine == std::string::npos)
        continue;
      std::string::size_type EntryNameEnd = Body.find(' ', ExtendLine);
      if (EntryNameEnd == std::string::npos)
        continue;
      const std::string EntryName =
          Body.substr(ExtendLine, EntryNameEnd - ExtendLine);

      std::string::size_type Switch = Body.find("switch i", Extend);
      if (Switch == std::string::npos)
        continue;
      std::string::size_type SwitchEnd = Body.find('\n', Switch);
      const std::string SwitchLine = Body.substr(Switch, SwitchEnd - Switch);
      EXPECT_EQ(SwitchLine.find(EntryName), std::string::npos)
          << "Switch must use the table index, not the loaded compact entry: "
          << SwitchLine << "\n"
          << Body;
      return;
    }
  FAIL() << "Expected a compact table-entry load/extension chain:\n" << Body;
}

static void expectInclusiveLastCase(const RunResult &R) {
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(llvmHasSwitchCase(R.out, 2))
      << "Expected the inclusive guard to retain table slot 2:\n"
      << R.out;
}

static void expectCasesZeroAndOne(const RunResult &R) {
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(llvmHasSwitchCase(R.out, 0)) << R.out;
  EXPECT_TRUE(llvmHasSwitchCase(R.out, 1)) << R.out;
}

// The physical index register can be reused after the table load but before
// the indirect branch.  Guard recovery must stay anchored at the load use
// point; tracing from the branch would mistake the later value for the index
// and drop the inclusive guard's final case.
TEST_F(JTE_X86_64, InclusiveBoundSurvivesPostLoadIndexClobber) {
  expectInclusiveLastCase(liftToLLVMIRUnopt(inclusivePostLoadClobberObj()));
}

// Conversely, a compiler may copy the guarded source register into a fresh
// register before using it as the table index.  Point-sensitive recovery must
// retain that pre-load alias and still associate the guard with the table.
TEST_F(JTE_X86_64, InclusiveBoundFollowsPreLoadIndexAlias) {
  expectInclusiveLastCase(liftToLLVMIRUnopt(inclusivePreLoadAliasObj()));
}

// A post-load copy from an independently guarded register must not be treated
// as index provenance.  The third physical relocation is deliberately
// adjacent to the two-entry masked table; consuming the unrelated inclusive
// guard would expose that unreachable poison slot as case 2.
TEST_F(JTE_X86_64, InclusiveBoundIgnoresPostLoadUnrelatedCopy) {
  auto R = liftToLLVMIRUnopt(inclusivePostLoadUnrelatedObj());
  expectCasesZeroAndOne(R);
  EXPECT_FALSE(llvmHasSwitchCase(R.out, 2)) << R.out;
  EXPECT_EQ(R.out.find("trunc i64 399"), std::string::npos) << R.out;
}

// A physical register reused before the table load denotes a new value
// lifetime.  The old r10 guard constrains arg1, while the new r10 table index
// comes from independently range-checked arg0; register-number equality must
// not expose slot 2.
TEST_F(JTE_X86_64, InclusiveBoundRejectsPreLoadRegisterReuse) {
  auto R = liftToLLVMIRUnopt(inclusivePreLoadReuseObj());
  expectCasesZeroAndOne(R);
  EXPECT_FALSE(llvmHasSwitchCase(R.out, 2)) << R.out;
}

// GCC bounds a switch on a structure field as `cmp dword [rdi], 2; ja` and
// loads the index again with `mov eax, [rdi]`, as MinGW's _matherr does.
// Nothing between the two loads writes memory, so they read one value: the
// guard bounds the index, and slot 3 is no case.
TEST_F(JTE_X86_64, GuardOnAFieldBoundsTheReloadedIndex) {
  auto R = liftToLowIR(fieldReloadObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = lowFunctionBody(R.out, "jt_field_reload");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x258:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x259:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x25A:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x2BB:4"), std::string::npos) << Body;
}

// A store between the two loads may write the field, and a load through
// another pointer reads another value: the guard bounds neither, so no table
// is proved.  The index may then be 3, and the jump dispatches by value on
// the labels the slots name, slot 3's among them.
TEST_F(JTE_X86_64, GuardOnAFieldBoundsNoOtherLoad) {
  auto R = liftToLowIR(fieldReloadObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  for (const char *Name : {"jt_field_reload_store", "jt_field_reload_other"}) {
    SCOPED_TRACE(Name);
    const std::string Body = lowFunctionBody(R.out, Name);
    ASSERT_FALSE(Body.empty()) << R.out;
    expectDispatchByValue(Body);
  }
}

static void verifyFieldOffsetReloads(const fs::path &Object,
                                     llvm::ArrayRef<const char *> Names,
                                     bool ExpectedRecovery) {
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  for (const char *Name : Names) {
    SCOPED_TRACE(Name);
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    if (ExpectedRecovery) {
      ASSERT_EQ(Low.JumpTables.size(), 1u);
      EXPECT_EQ(Low.JumpTables.front().Targets.size(), 3u);
      EXPECT_EQ(Low.JumpTables.front().SlotIndices,
                (std::vector<uint32_t>{0, 1, 2}));
    } else {
      EXPECT_TRUE(Low.JumpTables.empty());
    }
  }
}

// The real MinGW scanner guards AL/DL after a full-register calculation.
// Long independently authored arithmetic makes expansion of that calculation
// incomplete: only the exact reaching lane is needed to prove this switch.
static void verifyNarrowGuardLanes(const fs::path &Object,
                                   llvm::ArrayRef<const char *> Names,
                                   bool ExpectedRecovery) {
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  for (const char *Name : Names) {
    SCOPED_TRACE(Name);
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    if (!ExpectedRecovery) {
      EXPECT_TRUE(Low.JumpTables.empty());
      continue;
    }
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_EQ(Low.JumpTables.front().Targets.size(), 3u);
    EXPECT_EQ(Low.JumpTables.front().SlotIndices,
              (std::vector<uint32_t>{0, 1, 2}));

    llvm::LLVMContext Context;
    neverd::PipelineOptions Options;
    Options.LiftMode = true;
    Options.NoOpt = true;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries.insert(Function->Addr);
    auto Result = neverd::Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Error.empty()) << Result.Error;
    ASSERT_NE(Result.LlvmModule, nullptr);
    EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    std::string IR;
    llvm::raw_string_ostream Stream(IR);
    Result.LlvmModule->print(Stream, nullptr);
    const std::string Body = llvmFunctionBody(IR, Name);
    ASSERT_FALSE(Body.empty());
    EXPECT_TRUE(llvmHasSwitchCase(Body, 0)) << Body;
    EXPECT_TRUE(llvmHasSwitchCase(Body, 2)) << Body;
    EXPECT_FALSE(llvmHasSwitchCase(Body, 3)) << Body;

    neverd::CFGBuilder Exhausted;
    Exhausted.setMaskFixedPointEvidenceBudgetForTesting(0);
    EXPECT_TRUE(Exhausted.build(Image, Decoder, Function->Addr, Function->Name)
                    .JumpTables.empty());
  }
}

TEST_F(JTE_X86_32, NarrowGuardRetainsRootsWhenEscapeAuditIsIncomplete) {
  const auto Object =
      fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard_i386.o";
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  auto &Image = *ImageOrErr;
  auto *Function = Image.findSymbol("narrow_guard_scalar_return");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  auto Low = Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 3u);
  EXPECT_TRUE(Low.JumpTables.front().SuppressibleRelocationSlots.empty());
  for (auto Target : Low.JumpTables.front().Targets)
    EXPECT_TRUE(Low.OrdinaryModuleAnalysisRoots.count(Target));
}

TEST_F(JTE_X86_32, ReloadedGuardLiteralRequiresTheExactReachingStore) {
  for (const char *Object : {"test_jumptable_narrow_guard_i386.o",
                             "test_jumptable_narrow_guard_x64.o"}) {
    SCOPED_TRACE(Object);
    auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) / Object);
    ASSERT_TRUE(static_cast<bool>(ImageOrErr))
        << llvm::toString(ImageOrErr.takeError());
    auto &Image = *ImageOrErr;
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    for (const auto &[Name, Count] :
         {std::pair{"reloaded_guard", 3u}, std::pair{"reloaded_guard_copy", 3u},
          std::pair{"reloaded_guard_changed_sp", 0u},
          std::pair{"reloaded_guard_partial_sp", 0u},
          std::pair{"reloaded_guard_atomic", 0u},
          std::pair{"reloaded_guard_address", 0u},
          std::pair{"reloaded_guard_direct_address", 0u},
          std::pair{"reloaded_guard_changed", 4u},
          std::pair{"reloaded_guard_clobbered", 0u},
          std::pair{"reloaded_guard_call", 0u},
          std::pair{"reloaded_guard_wrong_slot", 0u},
          std::pair{"reloaded_guard_partial", 0u},
          std::pair{"reloaded_guard_root", 0u},
          std::pair{"reloaded_guard_pivot", 3u}}) {
      SCOPED_TRACE(Name);
      const auto *Function = Image.findSymbol(Name);
      ASSERT_NE(Function, nullptr);
      neverd::CFGBuilder Builder;
      const auto Low =
          Builder.build(Image, Decoder, Function->Addr, Function->Name);
      ASSERT_TRUE(Low.hasCompleteInstructionLift());
      if (std::string_view(Name).ends_with("_address")) {
        // In ET_REL the text starts at zero, so this real relocation has
        // exactly the scalar control's bits. Its address changes on relink.
        ASSERT_TRUE(std::any_of(
            Low.RelocatedInstructionAddressOccurrences.begin(),
            Low.RelocatedInstructionAddressOccurrences.end(),
            [](const neverd::RelocatedInstructionAddressOccurrence &Source) {
              return Source.TargetVA == 2 &&
                     Source.Provenance ==
                         neverd::ConstantAddressProvenance::CodeAddress;
            }));
      }
      if (!Count) {
        EXPECT_TRUE(Low.JumpTables.empty());
        continue;
      }
      ASSERT_EQ(Low.JumpTables.size(), 1u);
      EXPECT_EQ(Low.JumpTables.front().Targets.size(), Count);
      ASSERT_EQ(Low.JumpTables.front().SlotIndices.size(), Count);
      EXPECT_EQ(Low.JumpTables.front().SlotIndices.back(), Count - 1);
      neverd::CFGBuilder Exhausted;
      Exhausted.setMaskFixedPointEvidenceBudgetForTesting(0);
      EXPECT_TRUE(
          Exhausted.build(Image, Decoder, Function->Addr, Function->Name)
              .JumpTables.empty());
    }
  }
}

TEST_F(JTE_X86_64, ReloadedGuardExecutesTheOriginalSelection) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "requires an x86-64 Linux execution host";
#else
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires Clang";
  const auto Assembly = tmpFile("reloaded-guard.s");
  const auto Object = tmpFile("reloaded-guard.o");
  {
    std::ifstream Input(fs::path(TEST_SOURCE_DIR) /
                        "x86_64/test_jumptable_narrow_guard_x64.s");
    ASSERT_TRUE(Input.good());
    std::ofstream Out(Assembly);
    for (std::string Line; std::getline(Input, Line);) {
      if (Line.starts_with("NARROW_GUARD "))
        continue;
      if (Line.starts_with("RELOADED_GUARD ") &&
          Line != "RELOADED_GUARD reloaded_guard" &&
          Line != "RELOADED_GUARD reloaded_guard_copy, 8" &&
          Line != "RELOADED_GUARD reloaded_guard_changed, 1" &&
          Line != "RELOADED_GUARD reloaded_guard_pivot, 7")
        continue;
      Out << Line << '\n';
    }
  }
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"-target", "x86_64-linux-gnu", "-c",
                               Assembly.string(), "-o", Object.string()});
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto Harness = tmpFile("reloaded-guard.c");
  {
    std::ofstream Out(Harness);
    Out << R"(
extern unsigned long reloaded_guard(unsigned long);
extern unsigned long reloaded_guard_copy(unsigned long);
extern unsigned long reloaded_guard_changed(unsigned long);
extern unsigned long reloaded_guard_pivot(unsigned long);
int main(void) {
  const unsigned long inputs[] = {0, 1, 2, 3, 4, 255, 0xffffffffUL, ~0UL};
  for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
    unsigned long x = inputs[i], expected = x <= 2 ? 710 + x : 798;
    if (reloaded_guard(x) != expected ||
        reloaded_guard_copy(x) != expected ||
        reloaded_guard_pivot(x) != expected ||
        reloaded_guard_changed(x) != (x == 3 ? 799 : expected))
      return 1;
  }
  return 0;
}
)";
  }
  for (bool NoOpt : {false, true}) {
    SCOPED_TRACE(NoOpt);
    neverd::PipelineOptions Options;
    Options.LiftMode = true;
    Options.NoOpt = NoOpt;
    Options.EmitDumpOutput = false;
    for (const char *Name :
         {"reloaded_guard", "reloaded_guard_copy", "reloaded_guard_changed",
          "reloaded_guard_pivot"}) {
      const auto *Function = ImageOrErr->findSymbol(Name);
      ASSERT_NE(Function, nullptr);
      Options.OnlyFunctionEntries.insert(Function->Addr);
    }
    llvm::LLVMContext Context;
    auto Result = neverd::Pipeline().run(*ImageOrErr, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_NE(Result.LlvmModule, nullptr);
    EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    const auto IRFile = tmpFile("reloaded-guard.ll");
    {
      // The external compiler is the host execution oracle, not the
      // embedded LLVM parser. Print the established host-fixture copy;
      // verification above still checks the original module.
      std::ofstream(IRFile)
          << neverd::test::printHostCompilerFixture(*Result.LlvmModule);
    }
    for (const char *Optimization : {"-O0", "-O2"})
      for (const auto &Input : {Object, IRFile}) {
        SCOPED_TRACE(Optimization);
        SCOPED_TRACE(Input.string());
        const auto Exe = tmpFile("reloaded-guard");
        const auto Built =
            exec(NEVERD_TEST_CLANG, {Optimization, "-no-pie", Input.string(),
                                     Harness.string(), "-o", Exe.string()});
        ASSERT_TRUE(Built.ok()) << Built.err;
        const auto Run = exec(Exe.string(), {});
        EXPECT_TRUE(Run.ok()) << Run.err;
      }
  }
#endif
}

TEST_F(JTE_X86_32, NarrowGuardUsesTheExactFullRegisterDefinition) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_i386.o",
                         {"narrow_guard_low", "narrow_guard_high",
                          "narrow_guard_word", "narrow_guard_disjoint_write"},
                         true);
}

TEST_F(JTE_X86_32, NarrowGuardRejectsChangedOrUnboundedLanes) {
  verifyNarrowGuardLanes(
      fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard_i386.o",
      {"narrow_guard_changed_low", "narrow_guard_changed_full",
       "narrow_guard_other_lane", "narrow_guard_unextended",
       "narrow_guard_call"},
      false);
}

TEST_F(JTE_X86_64, NarrowGuardUsesTheExactFullRegisterDefinition) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_x64.o",
                         {"narrow_guard_low", "narrow_guard_high",
                          "narrow_guard_word", "narrow_guard_disjoint_write"},
                         true);
}

TEST_F(JTE_X86_64, NarrowGuardRejectsChangedOrUnboundedLanes) {
  verifyNarrowGuardLanes(
      fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard_x64.o",
      {"narrow_guard_changed_low", "narrow_guard_changed_full",
       "narrow_guard_other_lane", "narrow_guard_unextended",
       "narrow_guard_call"},
      false);
}

TEST_F(JTE_X86_64, FieldOffsetReloadSharesItsGuard) {
  verifyFieldOffsetReloads(fieldReloadObj(),
                           {"jt_field_offset_sext", "jt_field_offset_zext",
                            "jt_field_offset_negative"},
                           true);
}

TEST_F(JTE_X86_64, FieldOffsetReloadRejectsChangedAddressAndMemory) {
  verifyFieldOffsetReloads(
      fieldReloadObj(),
      {"jt_field_offset_different", "jt_field_offset_changed_base",
       "jt_field_offset_store", "jt_field_offset_call", "jt_field_offset_fence",
       "jt_field_offset_other_base", "jt_field_offset_narrow"},
      false);
}

TEST_F(JTE_X86_64, IndexIdentityMergesEqualDiamondDefinitions) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_diamond_agree");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x1F4:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x1F5:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x1F6:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityRejectsAmbiguousDiamondDefinitions) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_diamond_ambiguous");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x258:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x259:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x2BB:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityPreservesNonOverlappingHighByteWrite) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_ah_nonoverlap");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x2BC:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x2BD:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x2BE:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityKillsOverlappingHighByteWrite) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_ah_overlap");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x320:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x321:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x383:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityAcceptsExactSignExtension) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_sext_agree");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x384:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x385:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x386:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityDistinguishesZeroAndSignExtension) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_zext_sext_mismatch");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x3E8:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x3E9:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x44B:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityFollowsExactFrameSpillReload) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_spill_reload");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x44C:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x44D:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x44E:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityRevalidatesAfterCaseBackedge) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_case_backedge");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x4B0:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x4B1:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x513:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, CoverageInventoryExcludesPrunedProvisionalCases) {
  auto ImageOrErr = neverd::loadBinary(lostPublishedX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_lost_published_table");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr,
                                            "jt_identity_lost_published_table");

  size_t PublishedInstructions = 0;
  for (const neverd::LowBlock &Block : Low.Blocks)
    PublishedInstructions += Block.InstructionBoundaries.size();
  ASSERT_GT(PublishedInstructions, 0u);
  EXPECT_EQ(Low.DecodedInstructionCount, PublishedInstructions);
  EXPECT_EQ(Low.LiftedInstructionCount, PublishedInstructions);
  EXPECT_TRUE(Low.DecodeFailureAddresses.empty());
  EXPECT_TRUE(Low.UnsupportedInstructionAddresses.empty());
  EXPECT_TRUE(Low.TruncatedPathAddresses.empty());
  EXPECT_TRUE(Low.hasCompleteLiftCoverage());
}

TEST_F(JTE_X86_64,
       PublishedRelativeTableDropsRelocationOnlyInteriorDecodeRoot) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup");
  const neverd::Symbol *Case3 =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_case3");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_table");
  const neverd::Symbol *PeeledTable =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_peeled_table");
  const neverd::Symbol *PeeledBranch =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_peeled_branch");
  const neverd::Symbol *SeedBranch =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_seed_branch");
  const neverd::Symbol *LoopBranch =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_loop_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Case3, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_NE(PeeledTable, nullptr);
  ASSERT_NE(PeeledBranch, nullptr);
  ASSERT_NE(SeedBranch, nullptr);
  ASSERT_NE(LoopBranch, nullptr);

  const neverd::va_t RelocationSlot = Table->Addr + 12;
  ASSERT_EQ(Image.RelCodeRelocSlots.count(RelocationSlot), 1u);
  const uint8_t *Encoded = Image.readVA(RelocationSlot, sizeof(int32_t));
  ASSERT_NE(Encoded, nullptr);
  int32_t Displacement = 0;
  std::memcpy(&Displacement, Encoded, sizeof(Displacement));
  const neverd::va_t RelocationOnlyRoot = static_cast<neverd::va_t>(
      static_cast<int64_t>(RelocationSlot) + Displacement);
  ASSERT_EQ(RelocationOnlyRoot, Case3->Addr + 12);
  size_t MatchingRelativeSources = 0;
  for (neverd::va_t Slot : Image.RelCodeRelocSlots) {
    const uint8_t *Bytes = Image.readVA(Slot, sizeof(int32_t));
    if (!Bytes)
      continue;
    int32_t Relative = 0;
    std::memcpy(&Relative, Bytes, sizeof(Relative));
    MatchingRelativeSources +=
        static_cast<neverd::va_t>(static_cast<int64_t>(Slot) + Relative) ==
        RelocationOnlyRoot;
  }
  ASSERT_EQ(MatchingRelativeSources, 1u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  auto FindPublished = [&](const neverd::Symbol *Branch,
                           const neverd::Symbol *Base) {
    return std::find_if(Low.JumpTables.begin(), Low.JumpTables.end(),
                        [&](const neverd::JumpTable &Candidate) {
                          return Candidate.InsnAddr == Branch->Addr &&
                                 Candidate.HasBaseAddr &&
                                 Candidate.BaseAddr == Base->Addr;
                        });
  };
  const auto PublishedPeeledTable = FindPublished(PeeledBranch, PeeledTable);
  const auto PublishedSeedTable = FindPublished(SeedBranch, Table);
  const auto PublishedTable = FindPublished(LoopBranch, Table);
  ASSERT_NE(PublishedPeeledTable, Low.JumpTables.end());
  ASSERT_NE(PublishedSeedTable, Low.JumpTables.end());
  ASSERT_NE(PublishedTable, Low.JumpTables.end());
  EXPECT_EQ(PublishedPeeledTable->SlotIndices,
            (std::vector<uint32_t>{0, 2, 4, 6}));
  EXPECT_EQ(PublishedSeedTable->SlotIndices,
            (std::vector<uint32_t>{0, 2, 4, 6}));
  EXPECT_EQ(PublishedTable->SlotIndices,
            (std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6, 7}));
  const auto Case3Target =
      std::find(PublishedTable->Targets.begin(), PublishedTable->Targets.end(),
                Case3->Addr);
  ASSERT_NE(Case3Target, PublishedTable->Targets.end());
  const size_t Case3Position = static_cast<size_t>(
      std::distance(PublishedTable->Targets.begin(), Case3Target));
  ASSERT_EQ(PublishedTable->SlotIndices.size(), PublishedTable->Targets.size());
  EXPECT_EQ(PublishedTable->SlotIndices[Case3Position], 3u);
  auto IsStrictlyInsidePublishedInsn = [&](neverd::va_t Root) {
    return std::any_of(
        Low.Blocks.begin(), Low.Blocks.end(),
        [&](const neverd::LowBlock &Block) {
          return std::any_of(
              Block.InstructionBoundaries.begin(),
              Block.InstructionBoundaries.end(),
              [&](const neverd::LowInstructionBoundary &Boundary) {
                return Boundary.Address < Root &&
                       Root < Boundary.Address + Boundary.Size;
              });
        });
  };
  std::set<neverd::va_t> InteriorRelocationOnlyRoots;
  for (const neverd::JumpTable &Published : Low.JumpTables) {
    ASSERT_TRUE(Published.HasBaseAddr);
    ASSERT_TRUE(Published.IsRelative);
    ASSERT_EQ(Published.EntrySize, sizeof(int32_t));
    ASSERT_EQ(Published.SlotIndices.size(), Published.Targets.size());
    const uint64_t Stride = Published.EntryStride != 0 ? Published.EntryStride
                                                       : Published.EntrySize;
    for (size_t I = 0; I < Published.Targets.size(); ++I) {
      const neverd::va_t Slot =
          Published.BaseAddr + uint64_t(Published.SlotIndices[I]) * Stride;
      ASSERT_EQ(Image.RelCodeRelocSlots.count(Slot), 1u);
      const uint8_t *Bytes = Image.readVA(Slot, sizeof(int32_t));
      ASSERT_NE(Bytes, nullptr);
      int32_t Relative = 0;
      std::memcpy(&Relative, Bytes, sizeof(Relative));
      const neverd::va_t Root =
          static_cast<neverd::va_t>(static_cast<int64_t>(Slot) + Relative);
      if (IsStrictlyInsidePublishedInsn(Root))
        InteriorRelocationOnlyRoots.insert(Root);
      EXPECT_NE(std::find_if(Low.Blocks.begin(), Low.Blocks.end(),
                             [&](const neverd::LowBlock &Block) {
                               return Block.StartAddr == Published.Targets[I];
                             }),
                Low.Blocks.end());
    }
  }
  ASSERT_GE(InteriorRelocationOnlyRoots.size(), 4u);
  EXPECT_EQ(InteriorRelocationOnlyRoots.count(RelocationOnlyRoot), 1u);
  for (neverd::va_t Root : InteriorRelocationOnlyRoots) {
    EXPECT_EQ(std::count_if(Low.Blocks.begin(), Low.Blocks.end(),
                            [&](const neverd::LowBlock &Block) {
                              return Block.StartAddr == Root;
                            }),
              0);
    EXPECT_EQ(std::count_if(
                  Low.Blocks.begin(), Low.Blocks.end(),
                  [&](const neverd::LowBlock &Block) {
                    return std::any_of(
                        Block.InstructionBoundaries.begin(),
                        Block.InstructionBoundaries.end(),
                        [&](const neverd::LowInstructionBoundary &Boundary) {
                          return Boundary.Address == Root;
                        });
                  }),
              0);
  }
}

TEST_F(JTE_X86_64,
       RelativeRelocationRootSourceCacheIsBuildLocalAndStageReusable) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *MultiStage =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup");
  const neverd::Symbol *Small =
      Image.findSymbol("jt_identity_relative_reloc_direct_edge");
  ASSERT_NE(MultiStage, nullptr);
  ASSERT_NE(Small, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  (void)Builder.build(Image, Decoder, MultiStage->Addr, MultiStage->Name);
  EXPECT_EQ(Builder.relativeRelocationRootSourceCacheBuildCountForTesting(),
            1u);
  EXPECT_GT(Builder.relativeRelocationRootSourceCacheLookupCountForTesting(),
            1u)
      << "multi-stage block rebuilds must reuse one image-slot scan";

  (void)Builder.build(Image, Decoder, Small->Addr, Small->Name);
  EXPECT_EQ(Builder.relativeRelocationRootSourceCacheBuildCountForTesting(), 2u)
      << "a new build must invalidate even an unchanged BinaryImage";
  EXPECT_GE(Builder.relativeRelocationRootSourceCacheLookupCountForTesting(),
            1u);

  auto OtherOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(OtherOrErr))
      << llvm::toString(OtherOrErr.takeError());
  neverd::BinaryImage &Other = *OtherOrErr;
  const neverd::Symbol *OtherSmall =
      Other.findSymbol("jt_identity_relative_reloc_direct_edge");
  ASSERT_NE(OtherSmall, nullptr);
  ASSERT_NE(&Other, &Image);
  (void)Builder.build(Other, Decoder, OtherSmall->Addr, OtherSmall->Name);
  EXPECT_EQ(Builder.relativeRelocationRootSourceCacheBuildCountForTesting(), 3u)
      << "switching images must rebuild the reverse source index";
}

TEST_F(JTE_X86_64, RelativeRelocationRootRetainsProtectedSlot) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup");
  const neverd::Symbol *ProtectedTable =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_table");
  const neverd::Symbol *ProtectedCase =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_case3");
  const neverd::Symbol *LoopBranch =
      Image.findSymbol("jt_identity_relative_reloc_root_cleanup_loop_branch");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(ProtectedTable, nullptr);
  ASSERT_NE(ProtectedCase, nullptr);
  ASSERT_NE(LoopBranch, nullptr);
  const neverd::va_t ProtectedSlot = ProtectedTable->Addr + 12;
  const neverd::va_t ProtectedRoot = ProtectedCase->Addr + 12;
  const std::set<neverd::va_t> ProtectedSlots{ProtectedSlot};
  ASSERT_EQ(Image.RelCodeRelocSlots.count(ProtectedSlot), 1u);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  Builder.setProtectedJumpTableRelocationSlots(&ProtectedSlots);
  const neverd::LowFunc Protected =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  const auto PublishedLoop =
      std::find_if(Protected.JumpTables.begin(), Protected.JumpTables.end(),
                   [&](const neverd::JumpTable &Candidate) {
                     return Candidate.InsnAddr == LoopBranch->Addr &&
                            Candidate.HasBaseAddr &&
                            Candidate.BaseAddr == ProtectedTable->Addr;
                   });
  ASSERT_NE(PublishedLoop, Protected.JumpTables.end());
  EXPECT_FALSE(PublishedLoop->suppressesRelocationSlot(ProtectedSlot));
  ASSERT_EQ(PublishedLoop->Targets.size(), 8u);
  EXPECT_NE(std::find(PublishedLoop->Targets.begin(),
                      PublishedLoop->Targets.end(), ProtectedCase->Addr),
            PublishedLoop->Targets.end());
  EXPECT_EQ(std::count(PublishedLoop->Targets.begin(),
                       PublishedLoop->Targets.end(), ProtectedRoot),
            0u)
      << "ordinary root role must not become a selector target";
  EXPECT_NE(std::find_if(Protected.Blocks.begin(), Protected.Blocks.end(),
                         [&](const neverd::LowBlock &Block) {
                           return Block.StartAddr == ProtectedRoot;
                         }),
            Protected.Blocks.end());
  EXPECT_EQ(Protected.ModuleAnalysisRoots.count(ProtectedRoot), 1u);
  EXPECT_EQ(Protected.OrdinaryModuleAnalysisRoots.count(ProtectedRoot), 1u)
      << "an unsuppressed code relocation is an ordinary address-taken root";

  const auto RootBlock =
      std::find_if(Protected.Blocks.begin(), Protected.Blocks.end(),
                   [&](const neverd::LowBlock &Block) {
                     return Block.StartAddr == ProtectedRoot;
                   });
  ASSERT_NE(RootBlock, Protected.Blocks.end());
  neverd::LowFunc OrdinaryProbe = Protected;
  neverd::LowBlock ProbeBlock = *RootBlock;
  ProbeBlock.Id = 0;
  ProbeBlock.Preds.clear();
  ProbeBlock.Succs.clear();
  ProbeBlock.Ops.clear();
  ProbeBlock.InstructionBoundaries.clear();
  neverd::LowOp ReturnAddress;
  ReturnAddress.Opcode = neverd::NdOp::RETURN;
  ReturnAddress.Addr = ProtectedRoot;
  ReturnAddress.Seq = 0;
  ReturnAddress.addInput(
      neverd::NdVar::codeAddress(Function->Addr, Image.getPointerSize()));
  ProbeBlock.Ops.push_back(ReturnAddress);
  OrdinaryProbe.Blocks = {std::move(ProbeBlock)};
  OrdinaryProbe.JumpTables.clear();

  const neverd::pipeline_detail::ReturnedCodeEvidenceTestResult Returned =
      neverd::pipeline_detail::collectReturnedCodeEvidenceForTesting(
          Image, {OrdinaryProbe}, {Function->Addr});
  ASSERT_TRUE(Returned.AnalysisComplete);
  ASSERT_EQ(Returned.TargetsByFunction.size(), 1u);
  ASSERT_EQ(Returned.CompleteByFunction.size(), 1u);
  EXPECT_TRUE(Returned.CompleteByFunction.front());
  EXPECT_EQ(Returned.TargetsByFunction.front(),
            (std::set<neverd::va_t>{Function->Addr}))
      << "OrdinaryOnly traversal must seed the protected relocation root";
}

TEST_F(JTE_X86_64, RelativeRelocationRootRetainsIndependentDirectEdge) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_relative_reloc_direct_edge");
  const neverd::Symbol *DirectRoot =
      Image.findSymbol("jt_identity_relative_reloc_direct_edge_root");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(DirectRoot, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Direct =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Direct.JumpTables.size(), 1u);
  EXPECT_NE(std::find_if(Direct.Blocks.begin(), Direct.Blocks.end(),
                         [&](const neverd::LowBlock &Block) {
                           return Block.StartAddr == DirectRoot->Addr;
                         }),
            Direct.Blocks.end());
}

TEST_F(JTE_X86_64,
       RelativeRelocationRootKeepsPartiallySuppressedMultiSourceBoundary) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_relative_reloc_multi_source");
  const neverd::Symbol *Case1 =
      Image.findSymbol("jt_identity_relative_reloc_multi_source_case1");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_relative_reloc_multi_source_table");
  const neverd::Symbol *Pointer =
      Image.findSymbol("jt_identity_relative_reloc_multi_source_pointer");
  const neverd::Symbol *SeedPointer =
      Image.findSymbol("jt_identity_relative_reloc_multi_source_seed_pointer");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Case1, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_NE(Pointer, nullptr);
  ASSERT_NE(SeedPointer, nullptr);
  ASSERT_EQ(Image.RelCodeRelocSlots.count(Pointer->Addr), 1u);
  ASSERT_EQ(Image.RelCodeRelocSlots.count(Table->Addr + 4), 1u);
  ASSERT_EQ(Image.CodePtrRelocSlots.count(SeedPointer->Addr), 1u);

  const neverd::va_t MultiSourceRoot = Case1->Addr + 4;
  size_t MatchingRelativeSources = 0;
  for (neverd::va_t Slot : Image.RelCodeRelocSlots) {
    const uint8_t *Bytes = Image.readVA(Slot, sizeof(int32_t));
    if (!Bytes)
      continue;
    int32_t Relative = 0;
    std::memcpy(&Relative, Bytes, sizeof(Relative));
    MatchingRelativeSources +=
        static_cast<neverd::va_t>(static_cast<int64_t>(Slot) + Relative) ==
        MultiSourceRoot;
  }
  ASSERT_EQ(MatchingRelativeSources, 2u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(
      Builder.relativeRelocationRootSourceCountForTesting(MultiSourceRoot), 2u);
  EXPECT_EQ(Low.JumpTables[0].SlotIndices, (std::vector<uint32_t>{0, 1}));
  EXPECT_NE(std::find_if(Low.Blocks.begin(), Low.Blocks.end(),
                         [&](const neverd::LowBlock &Block) {
                           return Block.StartAddr == MultiSourceRoot;
                         }),
            Low.Blocks.end());
}

TEST(RelocationRootSuppressionOwners,
     RootReturnsWhenItsOnlyOwnerLosesReachability) {
  const neverd::va_t Owner = 0x1010;
  std::vector<std::set<neverd::va_t>> QueriedOwners;
  bool RootRestored = false;
  const std::set<neverd::va_t> FinalOwners =
      neverd::detail::refineRelocationRootSuppressionOwners(
          {Owner}, [&](const std::set<neverd::va_t> &Owners) {
            QueriedOwners.push_back(Owners);
            if (Owners.count(Owner)) {
              // The branch is reachable only through the overlap root that
              // its own table authority hides in this candidate graph.
              return std::set<neverd::va_t>{};
            }
            RootRestored = true;
            return std::set<neverd::va_t>{};
          });
  EXPECT_TRUE(FinalOwners.empty());
  EXPECT_TRUE(RootRestored);
  ASSERT_EQ(QueriedOwners.size(), 2u);
  EXPECT_EQ(QueriedOwners[0], (std::set<neverd::va_t>{Owner}));
  EXPECT_TRUE(QueriedOwners[1].empty());
}

TEST(RelocationRootSuppressionOwners,
     RefinementLimitRevokesAllAuthorityAndRebuildsFailClosed) {
  std::vector<std::set<neverd::va_t>> QueriedOwners;
  const std::set<neverd::va_t> FinalOwners =
      neverd::detail::refineRelocationRootSuppressionOwners(
          {1, 2, 3},
          [&](const std::set<neverd::va_t> &Owners) {
            QueriedOwners.push_back(Owners);
            if (Owners.empty())
              return Owners;
            std::set<neverd::va_t> Reachable = Owners;
            Reachable.erase(*Reachable.rbegin());
            return Reachable;
          },
          2);
  EXPECT_TRUE(FinalOwners.empty());
  ASSERT_EQ(QueriedOwners.size(), 3u);
  EXPECT_EQ(QueriedOwners[0], (std::set<neverd::va_t>{1, 2, 3}));
  EXPECT_EQ(QueriedOwners[1], (std::set<neverd::va_t>{1, 2}));
  EXPECT_TRUE(QueriedOwners[2].empty())
      << "cap exhaustion must rebuild once with no suppression authority";
}

TEST(RelocationRootSourceCache, EqualRangeMergesEveryRelativeSource) {
  const neverd::va_t Root = 0x2000;
  const std::vector<std::pair<neverd::va_t, neverd::va_t>> SortedSources{
      {0x1000, 0x40}, {Root, 0x80}, {Root, 0x84}, {0x3000, 0xc0}};
  std::map<neverd::va_t, std::set<neverd::va_t>> RootSources;
  neverd::detail::mergeRelativeRelocationRootSources(SortedSources, {Root},
                                                     RootSources);
  ASSERT_EQ(RootSources.size(), 1u);
  EXPECT_EQ(RootSources.at(Root), (std::set<neverd::va_t>{0x80, 0x84}));
}

TEST_F(JTE_X86_64,
       LostPublishedTableRemainsOpaqueBranchAfterNormalRevalidation) {
  auto Low = liftToLowIR(lostPublishedX64Obj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string Body =
      lowFunctionBody(Low.out, "jt_identity_lost_published_table");
  ASSERT_FALSE(Body.empty()) << Low.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;

  auto LLVM = liftToLLVMIRUnopt(lostPublishedX64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_identity_lost_published_table");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_NE(LLVMBody.find("llvm.trap"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
}

TEST_F(JTE_X86_64, FreshBuilderRetainsPreviouslyPublishedOpaqueBranchIdentity) {
  auto ImageOrErr = neverd::loadBinary(lostPublishedX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_fresh_published_table");
  const neverd::Symbol *Observer =
      Image.findSymbol("jt_identity_fresh_published_observer");
  const neverd::Symbol *IndirectCall =
      Image.findSymbol("jt_identity_fresh_published_indirect_call");
  const neverd::Symbol *Storage =
      Image.findSymbol("jt_identity_fresh_published_table_storage");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Observer, nullptr);
  ASSERT_NE(IndirectCall, nullptr);
  ASSERT_NE(Storage, nullptr);

  const std::set<neverd::va_t> Entries{Function->Addr, Observer->Addr,
                                       IndirectCall->Addr};
  neverd::Decoder FirstDecoder;
  ASSERT_TRUE(FirstDecoder.init(neverd::Arch::X64));
  neverd::CFGBuilder FirstBuilder;
  FirstBuilder.setKnownFuncEntries(&Entries);
  const neverd::LowFunc First =
      FirstBuilder.build(Image, FirstDecoder, Function->Addr, Function->Name);
  ASSERT_EQ(First.JumpTables.size(), 1u);
  const neverd::va_t Branch = First.JumpTables.front().InsnAddr;
  ASSERT_EQ(First.JumpTables.front().Targets.size(), 2u);
  ASSERT_NE(
      std::find(First.JumpTables.front().SuppressibleRelocationSlots.begin(),
                First.JumpTables.front().SuppressibleRelocationSlots.end(),
                Storage->Addr),
      First.JumpTables.front().SuppressibleRelocationSlots.end());
  ASSERT_EQ(First.EverPublishedJumpTableBranchAddresses.count(Branch), 1u);

  // Protecting slot zero makes case 0 an independent proof root.  Even without
  // history, full-object storage and authoritative local target ownership
  // preserve the unresolved dispatch as an opaque branch.  Published history
  // remains a separate, one-shot fact checked below.
  const std::set<neverd::va_t> ProtectedSlots{Storage->Addr};
  neverd::Decoder NoSeedDecoder;
  ASSERT_TRUE(NoSeedDecoder.init(neverd::Arch::X64));
  neverd::CFGBuilder NoSeedBuilder;
  NoSeedBuilder.setKnownFuncEntries(&Entries);
  NoSeedBuilder.setProtectedJumpTableRelocationSlots(&ProtectedSlots);
  const neverd::LowFunc NoSeed =
      NoSeedBuilder.build(Image, NoSeedDecoder, Function->Addr, Function->Name);
  ASSERT_TRUE(NoSeed.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(NoSeed, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(NoSeed, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(NoSeed.UnsafeIndirectBranchAddresses.count(Branch), 1u);
  EXPECT_TRUE(NoSeed.EverPublishedJumpTableBranchAddresses.empty());

  neverd::Decoder SeededDecoder;
  ASSERT_TRUE(SeededDecoder.init(neverd::Arch::X64));
  neverd::CFGBuilder SeededBuilder;
  SeededBuilder.setKnownFuncEntries(&Entries);
  SeededBuilder.setProtectedJumpTableRelocationSlots(&ProtectedSlots);
  std::set<neverd::va_t> SeedHistory =
      First.EverPublishedJumpTableBranchAddresses;
  SeedHistory.insert(Function->Addr); // current, but not an indirect branch
  SeedHistory.insert(Storage->Addr);  // data, not a current instruction
  SeededBuilder.setPreviouslyPublishedJumpTableBranches(&SeedHistory);
  const neverd::LowFunc Seeded =
      SeededBuilder.build(Image, SeededDecoder, Function->Addr, Function->Name);
  ASSERT_TRUE(Seeded.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Seeded, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Seeded, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Seeded.EverPublishedJumpTableBranchAddresses.count(Branch), 1u);
  EXPECT_EQ(Seeded.EverPublishedJumpTableBranchAddresses.size(), 1u);
  EXPECT_EQ(Seeded.UnsafeIndirectBranchAddresses.count(Branch), 1u);

  // A history seed is scoped to exactly one build.  Reusing the public
  // builder without another setter call must neither dereference the caller's
  // old set nor inject the previous function/build's branch identities.
  neverd::Decoder ReusedDecoder;
  ASSERT_TRUE(ReusedDecoder.init(neverd::Arch::X64));
  const neverd::LowFunc Reused =
      SeededBuilder.build(Image, ReusedDecoder, Function->Addr, Function->Name);
  ASSERT_TRUE(Reused.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Reused, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Reused, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Reused.UnsafeIndirectBranchAddresses.count(Branch), 1u);
  EXPECT_TRUE(Reused.EverPublishedJumpTableBranchAddresses.empty());

  const std::set<neverd::va_t> CallSeed{IndirectCall->Addr};
  neverd::Decoder CallDecoder;
  ASSERT_TRUE(CallDecoder.init(neverd::Arch::X64));
  neverd::CFGBuilder CallBuilder;
  CallBuilder.setKnownFuncEntries(&Entries);
  CallBuilder.setPreviouslyPublishedJumpTableBranches(&CallSeed);
  const neverd::LowFunc CallControl = CallBuilder.build(
      Image, CallDecoder, IndirectCall->Addr, IndirectCall->Name);
  EXPECT_TRUE(CallControl.EverPublishedJumpTableBranchAddresses.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(CallControl, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(CallControl.UnsafeIndirectBranchAddresses.empty());

  neverd::LowToMedConverter Converter;
  Converter.setBinaryImage(&Image);
  neverd::MedFunc Med =
      Converter.convert(Seeded, neverd::Arch::X64, neverd::BinaryFormat::ELF);
  llvm::LLVMContext Context;
  auto Module = neverd::MedLLVMEmitter().emit(
      {Med}, Context, "fresh-builder-ever-published", neverd::Arch::X64, {},
      &Image, neverd::BinaryFormat::ELF);
  ASSERT_NE(Module, nullptr);
  std::string IR;
  llvm::raw_string_ostream OS(IR);
  Module->print(OS, nullptr);
  OS.flush();
  const std::string Body = llvmFunctionBody(IR, Function->Name);
  ASSERT_FALSE(Body.empty()) << IR;
  EXPECT_NE(Body.find("llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(recoveredSwitchCount(Body), 0u) << Body;

  DirectPipelineRun PipelineRun = runPipelineWithEvidenceBudget(Image, 256);
  ASSERT_TRUE(PipelineRun.Result.Success) << PipelineRun.Result.Error;
  const neverd::LowFunc *PipelineLow =
      findLowFunction(PipelineRun.Result, Function->Name);
  ASSERT_NE(PipelineLow, nullptr);
  EXPECT_TRUE(PipelineLow->JumpTables.empty());
  EXPECT_EQ(PipelineLow->EverPublishedJumpTableBranchAddresses.count(Branch),
            1u);
  EXPECT_EQ(PipelineLow->UnsafeIndirectBranchAddresses.count(Branch), 1u);
  EXPECT_TRUE(lowFunctionHasOpcode(*PipelineLow, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(*PipelineLow, neverd::NdOp::INDIR_CALL));
  const std::string PipelineBody =
      llvmFunctionBody(PipelineRun.LLVMIR, Function->Name);
  ASSERT_FALSE(PipelineBody.empty()) << PipelineRun.LLVMIR;
  EXPECT_NE(PipelineBody.find("llvm.trap"), std::string::npos) << PipelineBody;
  EXPECT_EQ(recoveredSwitchCount(PipelineBody), 0u) << PipelineBody;
}

TEST_F(JTE_X86_64, IndexIdentityRejectsAtomicFrameOverwrite) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_atomic_overwrite");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x514:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x515:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x577:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityRejectsCrossFrameBaseOverwrite) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body =
      lowFunctionBody(R.out, "jt_identity_cross_frame_overwrite");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x578:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x579:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x5DB:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityRejectsEscapedFrameSlotAcrossCall) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_call_overwrite");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x640:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x641:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x6A3:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, IndexIdentityRejectsMayAliasSelectStore) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_select_store_alias");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x6A4:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x6A5:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x707:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceRejectsPathAmbiguousFlagsAtJoin) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_flags_diamond");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x708:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x709:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x76B:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceChecksTableReachingBranchPolarity) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_reversed_polarity");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x76C:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x76D:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x7CF:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceIntersectsSequentialUpperBounds) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body =
      lowFunctionBody(R.out, "jt_identity_redundant_weaker_inclusive");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x7D0:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x7D1:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x833:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceRejectsPeriodicAliasOutsideSamplePrefix) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_guard_periodic_alias");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceRejectsSignedNegativeHalfDomain) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_guard_signed_negative_alias");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, SemanticGuardRejectionDoesNotCaptureSizedCallbackTailCall) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_guard_signed_callback_tailcall");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_guard_signed_callback_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 2u * 8u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::RETURN));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, GuardEvidenceStopsAtOverlappingSubregisterWrite) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_guard_overlapping_write");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceRejectsBoundBeyondDiscoveryWindow) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_guard_bound_beyond_sample");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceFindsPostLaidOutLargeBound) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_postlaid_guard_large");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceAcceptsPostLaidOutDensePrefix) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_postlaid_guard_four");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xF3C:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xF3D:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xF3E:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xF3F:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceMemoizesSharedExpressionDag) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_guard_shared_dag_budget");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xFA0:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xFA1:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xFA2:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xFA3:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceStopsAtMatchedIndexBeforeWideAncestor) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_guard_wide_ancestor");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 7u);
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, GuardEvidenceSeparatesValueHistoryFromSyntaxDepth) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  for (const auto &[Name, ExpectedTables] :
       {std::pair{"jt_identity_guard_long_predecessors", 1u},
        std::pair{"jt_identity_guard_unrelated_predecessors", 0u},
        std::pair{"jt_identity_guard_changed_low_byte", 0u},
        std::pair{"jt_identity_guard_depth_budget", 0u}}) {
    SCOPED_TRACE(Name);
    const auto *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(Image, Decoder, Function->Addr, Name);
    ASSERT_TRUE(Low.hasCompleteInstructionLift());
    if (std::string_view(Name) != "jt_identity_guard_depth_budget")
      EXPECT_GE(Low.Blocks.size(), 80u);
    ASSERT_EQ(Low.JumpTables.size(), ExpectedTables);
    EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
    if (ExpectedTables) {
      EXPECT_EQ(Low.JumpTables.front().Targets.size(), 128u);
      std::set<uint64_t> CaseValues;
      for (const auto Target : Low.JumpTables.front().Targets) {
        const auto Block = std::find_if(Low.Blocks.begin(), Low.Blocks.end(),
                                        [&](const auto &Candidate) {
                                          return Candidate.StartAddr == Target;
                                        });
        ASSERT_NE(Block, Low.Blocks.end());
        EXPECT_TRUE(std::any_of(
            Block->Ops.begin(), Block->Ops.end(),
            [](const auto &Op) { return Op.Opcode == neverd::NdOp::RETURN; }));
        std::set<uint64_t> TargetValues;
        for (const auto &Op : Block->Ops)
          for (unsigned I = 0; I < Op.NumInputs; ++I)
            if (Op.Inputs[I].isConst() && Op.Inputs[I].Size == 4 &&
                Op.Inputs[I].Offset >= 5100 && Op.Inputs[I].Offset <= 5103)
              TargetValues.insert(Op.Inputs[I].Offset);
        ASSERT_EQ(TargetValues.size(), 1u);
        CaseValues.insert(*TargetValues.begin());
      }
      EXPECT_EQ(CaseValues, (std::set<uint64_t>{5100, 5101, 5102, 5103}));
      EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
      EXPECT_TRUE(Low.TruncatedPathAddresses.empty());
    }
  }
}

TEST_F(JTE_X86_64, GuardEvidenceDepthBudgetFailsClosed) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_guard_depth_budget");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, GuardEvidenceControlBatchBudgetFailsClosed) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_identity_guard_control_budget");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, JumpTableRejectsNextFunctionInteriorTarget) {
  auto Low = liftToLowIR(targetOwnershipX64Obj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string Body = lowFunctionBody(
      Low.out, "jt_target_ownership_rejects_next_function_interior");
  ASSERT_FALSE(Body.empty()) << Low.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x1387:4"), std::string::npos)
      << "an interior address in the next known function is not owned by the "
         "current jump table:\n"
      << Body;
}

TEST_F(JTE_X86_64, JumpTableAcceptsExplicitSameOwnerUnwindFragment) {
  auto ImageOrErr = neverd::loadBinary(targetOwnershipX64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Owner =
      Image.findSymbol("jt_target_ownership_rejects_next_function_interior");
  const neverd::Symbol *Foreign =
      Image.findSymbol("jt_target_ownership_foreign_function");
  ASSERT_NE(Owner, nullptr);
  ASSERT_NE(Foreign, nullptr);
  ASSERT_NE(Owner->Size, 0u);
  ASSERT_GT(Foreign->Size, 1u);

  Image.ExceptionMetadata.Functions.clear();
  neverd::ExceptionFunction Primary;
  Primary.Kind = neverd::RuntimeFunctionKind::Primary;
  Primary.CodeRange = {Owner->Addr, Owner->Addr + Owner->Size};
  Image.ExceptionMetadata.Functions.push_back(Primary);
  neverd::ExceptionFunction Fragment;
  Fragment.Kind = neverd::RuntimeFunctionKind::Fragment;
  Fragment.CodeRange = {Foreign->Addr + 1, Foreign->Addr + Foreign->Size};
  Fragment.PrimaryFunctionIndex = 0;
  Fragment.ChainedPrimaryRange = Primary.CodeRange;
  Image.ExceptionMetadata.Functions.push_back(Fragment);
  Image.ExceptionMetadata.rebuildIndex();

  std::set<neverd::va_t> Entries{Owner->Addr, Foreign->Addr};
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Owner->Addr, Owner->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  ASSERT_EQ(Low.JumpTables.front().Targets.size(), 2u);
  EXPECT_NE(std::find(Low.JumpTables.front().Targets.begin(),
                      Low.JumpTables.front().Targets.end(), Foreign->Addr + 1),
            Low.JumpTables.front().Targets.end())
      << "a fragment is an out-of-range case only when unwind metadata links "
         "it to this exact primary function";
}

TEST_F(JTE_X86_64, ModuloBoundRecoversClangO0U140FrameReload) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_u140_spill_reload_loop");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Function->Size, 0u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const neverd::JumpTable &JT = Low.JumpTables.front();
  ASSERT_EQ(JT.Targets.size(), 140u);
  EXPECT_EQ(std::set<neverd::va_t>(JT.Targets.begin(), JT.Targets.end()).size(),
            140u);
  ASSERT_TRUE(JT.HasDispatchSlotMap);
  ASSERT_EQ(JT.SlotIndices.size(), 140u);
  for (uint32_t Slot = 0; Slot < 140; ++Slot)
    EXPECT_EQ(JT.SlotIndices[Slot], Slot);
  uint64_t PhysicalSlots = 0;
  for (const neverd::JumpTableStorageRange &Range : JT.StorageRanges) {
    PhysicalSlots += Range.PhysicalSlotCount;
    EXPECT_EQ(Range.EntrySize, 4u);
    EXPECT_EQ(Range.EntryStride, 4u);
  }
  EXPECT_EQ(PhysicalSlots, 140u);
}

TEST_F(JTE_X86_64, ModuloBoundProvesObservedHighHalfReciprocal) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));

  const neverd::Symbol *Exact = Image.findSymbol("jt_modulo_high64_u7");
  ASSERT_NE(Exact, nullptr);
  neverd::CFGBuilder ExactBuilder;
  const neverd::LowFunc Recovered =
      ExactBuilder.build(Image, Decoder, Exact->Addr, Exact->Name);
  ASSERT_EQ(Recovered.JumpTables.size(), 1u);
  EXPECT_EQ(Recovered.JumpTables.front().Targets.size(), 7u);
  EXPECT_TRUE(Recovered.UnsafeIndirectBranchAddresses.empty());

  const neverd::Symbol *Underestimate =
      Image.findSymbol("jt_modulo_high64_u7_underestimate");
  ASSERT_NE(Underestimate, nullptr);
  neverd::CFGBuilder UnsafeBuilder;
  const neverd::LowFunc Unsafe = UnsafeBuilder.build(
      Image, Decoder, Underestimate->Addr, Underestimate->Name);
  EXPECT_TRUE(Unsafe.JumpTables.empty())
      << "an underestimating reciprocal cannot prove an unsigned domain";
  EXPECT_TRUE(lowFunctionHasOpcode(Unsafe, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Unsafe.EverPublishedJumpTableBranchAddresses.empty());

  const neverd::Symbol *Overestimate =
      Image.findSymbol("jt_modulo_high64_u7_overestimate");
  ASSERT_NE(Overestimate, nullptr);
  neverd::CFGBuilder OverestimateBuilder;
  const neverd::LowFunc Overestimated = OverestimateBuilder.build(
      Image, Decoder, Overestimate->Addr, Overestimate->Name);
  EXPECT_TRUE(Overestimated.JumpTables.empty())
      << "a reciprocal with too much accumulated error cannot prove a domain";
  EXPECT_TRUE(lowFunctionHasOpcode(Overestimated, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Overestimated.EverPublishedJumpTableBranchAddresses.empty());

  auto BuildWithBudget = [&](size_t Budget) {
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    return Builder.build(Image, Decoder, Exact->Addr, Exact->Name);
  };
  auto RecoveredWithBudget = [&](size_t Budget) {
    const neverd::LowFunc Low = BuildWithBudget(Budget);
    return Low.JumpTables.size() == 1u &&
           Low.JumpTables.front().Targets.size() == 7u;
  };
  size_t Lo = 1;
  size_t Hi = neverd::limits::kMaxJumpTableMaskFixedPointEvidenceWork;
  while (Lo < Hi) {
    const size_t Mid = Lo + (Hi - Lo) / 2;
    if (RecoveredWithBudget(Mid))
      Hi = Mid;
    else
      Lo = Mid + 1;
  }
  ASSERT_GT(Lo, 1u);
  EXPECT_TRUE(RecoveredWithBudget(Lo));
  const neverd::LowFunc Exhausted = BuildWithBudget(Lo - 1);
  EXPECT_TRUE(Exhausted.JumpTables.empty())
      << "exhausted evidence cannot publish reciprocal-derived edges";
  EXPECT_TRUE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(Exhausted.UnsafeIndirectBranchAddresses.empty());
  EXPECT_TRUE(Exhausted.EverPublishedJumpTableBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundRejectsHighHalfMergeUpperSlice) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_high64_merge_upper_slice");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  // The upper dword is zero on both paths.  With x=7, subtracting 7q yields
  // 0xfffffff9, so no table target can be certified or published.
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(Low.EverPublishedJumpTableBranchAddresses.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundRejectsDeadExactProducer) {
  auto ImageOrErr = neverd::loadBinary(moduloDeadProducerObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_u140_dead_producer");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Function->Size, 0u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(Low.EverPublishedJumpTableBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundRejectsIndependentQuotientRoot) {
  auto R = liftToLowIR(moduloDomainObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      lowFunctionBody(R.out, "jt_modulo_independent_quotient");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_TRUE(Body.find("INDIR_CALL") != std::string::npos ||
              Body.find("INDIR_BR") != std::string::npos)
      << Body;
  expectIndirectDispatchHasNoStaticSuccessors(Body);

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_modulo_independent_quotient");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(recoveredSwitchCount(LLVMBody), 0u) << LLVMBody;

  auto High = liftToHighIR(moduloDomainObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_modulo_independent_quotient");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(recoveredHighSwitchCount(HighBody), 0u) << HighBody;
}

TEST_F(JTE_X86_64, ModuloRejectedSizedMixedSelfEntryTableStaysOpaque) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_sized_mixed_callback");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_64, SizedCallbackTableCannotOverrideIncompleteResolverEvidence) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_callback_graph_incomplete");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_modulo_callback_graph_incomplete_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 2u * 8u);

  auto BuildWithBudget = [&](std::optional<size_t> Budget) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };
  auto IsTailCall = [](const neverd::LowFunc &Low) {
    return Low.JumpTables.empty() &&
           lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL) &&
           !lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR);
  };

  const neverd::LowFunc Full = BuildWithBudget(std::nullopt);
  ASSERT_TRUE(IsTailCall(Full));

  size_t Lo = 1;
  size_t Hi = neverd::limits::kMaxJumpTableMaskFixedPointEvidenceWork;
  while (Lo < Hi) {
    const size_t Mid = Lo + (Hi - Lo) / 2;
    if (IsTailCall(BuildWithBudget(Mid)))
      Hi = Mid;
    else
      Lo = Mid + 1;
  }
  ASSERT_GT(Lo, 1u);
  ASSERT_TRUE(IsTailCall(BuildWithBudget(Lo)));

  const neverd::LowFunc Exhausted = BuildWithBudget(Lo - 1);
  EXPECT_TRUE(Exhausted.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(Exhausted.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, UnsizedRelativeIdentityClassifiesWholeOwnerRun) {
  auto ImageOrErr = neverd::loadBinary(relativeIdentityObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;

  const neverd::Symbol *ForeignTarget =
      Image.findSymbol("jt_relative_identity_foreign_target");
  ASSERT_NE(ForeignTarget, nullptr);
  ASSERT_TRUE(Image.hasFunctionSymbolAt(ForeignTarget->Addr));
  for (llvm::StringRef TableName :
       {"jt_modulo_unsized_relative_mixed_table",
        "jt_modulo_unsized_relative_foreign_table",
        "jt_modulo_unsized_relative_unknown_table"}) {
    const neverd::Symbol *Table = Image.findSymbol(TableName);
    ASSERT_NE(Table, nullptr) << TableName.str();
    ASSERT_EQ(Table->Size, 0u) << TableName.str();
    EXPECT_EQ(std::count_if(Image.RelCodeRelocSlots.begin(),
                            Image.RelCodeRelocSlots.end(),
                            [&](neverd::va_t Slot) {
                              return Slot >= Table->Addr &&
                                     Slot < Table->Addr + 3u * 4u;
                            }),
              3)
        << TableName.str();
  }
  const neverd::Symbol *UnknownTwoTable =
      Image.findSymbol("jt_modulo_unsized_relative_unknown_two_table");
  ASSERT_NE(UnknownTwoTable, nullptr);
  ASSERT_EQ(UnknownTwoTable->Size, 0u);
  EXPECT_EQ(std::count_if(Image.RelCodeRelocSlots.begin(),
                          Image.RelCodeRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= UnknownTwoTable->Addr &&
                                   Slot < UnknownTwoTable->Addr + 2u * 4u;
                          }),
            2);

  auto Build = [&](llvm::StringRef Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr) << Name.str();
    if (!Function)
      return neverd::LowFunc{};
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Mixed =
      Build("jt_modulo_unsized_relative_mixed_callback");
  EXPECT_TRUE(Mixed.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Mixed, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Mixed, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(Mixed.UnsafeIndirectBranchAddresses.empty());

  const neverd::LowFunc Foreign =
      Build("jt_modulo_unsized_relative_foreign_callback");
  EXPECT_TRUE(Foreign.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Foreign, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(Foreign, neverd::NdOp::RETURN));
  EXPECT_FALSE(lowFunctionHasOpcode(Foreign, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Foreign.UnsafeIndirectBranchAddresses.empty());

  const neverd::LowFunc Unknown =
      Build("jt_modulo_unsized_relative_unknown_callback");
  EXPECT_TRUE(Unknown.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Unknown, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Unknown, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(Unknown.UnsafeIndirectBranchAddresses.empty());

  const neverd::LowFunc UnknownTwo =
      Build("jt_modulo_unsized_relative_unknown_two_callback");
  EXPECT_TRUE(UnknownTwo.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(UnknownTwo, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(UnknownTwo, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(UnknownTwo.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, RelocationRunLimitRequiresCompleteIdentityScan) {
  auto ImageOrErr = neverd::loadBinary(relativeIdentityObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  constexpr uint64_t Limit = neverd::limits::kMaxJumpTableEntries;

  const neverd::Symbol *ExactTable =
      Image.findSymbol("jt_identity_exact_limit_foreign_table");
  const neverd::Symbol *AbsoluteOverflow =
      Image.findSymbol("jt_identity_over_limit_absolute_table");
  const neverd::Symbol *RelativeOverflow =
      Image.findSymbol("jt_identity_over_limit_relative_table");
  ASSERT_NE(ExactTable, nullptr);
  ASSERT_NE(AbsoluteOverflow, nullptr);
  ASSERT_NE(RelativeOverflow, nullptr);
  ASSERT_EQ(ExactTable->Size, Limit * 8u);
  ASSERT_EQ(AbsoluteOverflow->Size, 0u);
  ASSERT_EQ(RelativeOverflow->Size, 0u);

  auto CountSlots = [](const std::set<neverd::va_t> &Slots, neverd::va_t Base,
                       uint64_t Count, uint64_t Stride) {
    return std::count_if(Slots.begin(), Slots.end(), [&](neverd::va_t Slot) {
      return Slot >= Base && Slot < Base + Count * Stride;
    });
  };
  EXPECT_EQ(CountSlots(Image.CodePtrRelocSlots, ExactTable->Addr, Limit, 8),
            Limit);
  EXPECT_EQ(CountSlots(Image.CodePtrRelocSlots, AbsoluteOverflow->Addr,
                       Limit + 1u, 8),
            Limit + 1u);
  EXPECT_EQ(CountSlots(Image.RelCodeRelocSlots, RelativeOverflow->Addr,
                       Limit + 1u, 4),
            Limit + 1u);
  bool ExactComplete = false;
  EXPECT_EQ(
      neverd::countCodePtrRelocRun(Image, ExactTable->Addr, 8, &ExactComplete),
      Limit);
  EXPECT_TRUE(ExactComplete);
  bool AbsoluteComplete = true;
  EXPECT_EQ(neverd::countCodePtrRelocRun(Image, AbsoluteOverflow->Addr, 8,
                                         &AbsoluteComplete),
            Limit);
  EXPECT_FALSE(AbsoluteComplete);
  bool RelativeComplete = true;
  EXPECT_EQ(neverd::countRelCodeRelocRun(Image, RelativeOverflow->Addr, 4,
                                         &RelativeComplete),
            Limit);
  EXPECT_FALSE(RelativeComplete);

  auto Build = [&](const neverd::BinaryImage &CandidateImage,
                   llvm::StringRef Name) {
    const neverd::Symbol *Function = CandidateImage.findSymbol(Name);
    EXPECT_NE(Function, nullptr) << Name.str();
    if (!Function)
      return neverd::LowFunc{};
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(CandidateImage.Arch, CandidateImage.Mode));
    neverd::CFGBuilder Builder;
    return Builder.build(CandidateImage, Decoder, Function->Addr,
                         Function->Name);
  };
  for (llvm::StringRef Name : {"jt_identity_over_limit_absolute_callback",
                               "jt_identity_over_limit_relative_callback"}) {
    const neverd::LowFunc Overflow = Build(Image, Name);
    EXPECT_TRUE(Overflow.JumpTables.empty()) << Name.str();
    EXPECT_TRUE(lowFunctionHasOpcode(Overflow, neverd::NdOp::INDIR_BR))
        << Name.str();
    EXPECT_FALSE(lowFunctionHasOpcode(Overflow, neverd::NdOp::INDIR_CALL))
        << Name.str();
    EXPECT_FALSE(Overflow.UnsafeIndirectBranchAddresses.empty()) << Name.str();
  }

  auto SizedImageOrErr = neverd::loadBinary(relativeIdentityObj());
  ASSERT_TRUE(static_cast<bool>(SizedImageOrErr))
      << llvm::toString(SizedImageOrErr.takeError());
  neverd::BinaryImage &SizedImage = *SizedImageOrErr;
  auto AbsoluteSymbol =
      std::find_if(SizedImage.Symbols.begin(), SizedImage.Symbols.end(),
                   [&](const neverd::Symbol &S) {
                     return S.Name == "jt_identity_over_limit_absolute_table";
                   });
  ASSERT_NE(AbsoluteSymbol, SizedImage.Symbols.end());
  AbsoluteSymbol->Size = (Limit + 1u) * 8u;
  const neverd::LowFunc SizedOverflow =
      Build(SizedImage, "jt_identity_over_limit_absolute_callback");
  EXPECT_TRUE(SizedOverflow.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(SizedOverflow, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(SizedOverflow, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(SizedOverflow.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloRejectedUnsizedMixedTableUsesFullRawRun) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_unsized_mixed_callback");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_modulo_unsized_mixed_callback_table");
  const neverd::Symbol *Next =
      Image.findSymbol("jt_modulo_unsized_mixed_next_anchor");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_NE(Next, nullptr);
  EXPECT_EQ(Table->Size, 0u);
  EXPECT_EQ(Next->Addr, Table->Addr + 3u * 8u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_64,
       ModuloRejectedUnsizedInteriorAnchorDoesNotTruncateMixedTable) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_unsized_interior_anchor_mixed_callback");
  const neverd::Symbol *Table = Image.findSymbol(
      "jt_modulo_unsized_interior_anchor_mixed_callback_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  EXPECT_EQ(Table->Size, 0u);
  EXPECT_EQ(std::count_if(
                Image.CodePtrRelocSlots.begin(), Image.CodePtrRelocSlots.end(),
                [&](neverd::va_t Slot) {
                  return Slot >= Table->Addr && Slot < Table->Addr + 3u * 8u;
                }),
            3);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64,
       ModuloRejectedUnsizedInteriorAnchorKeepsUnknownTargetOpaque) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_unsized_interior_anchor_unknown_callback");
  const neverd::Symbol *Table = Image.findSymbol(
      "jt_modulo_unsized_interior_anchor_unknown_callback_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  EXPECT_EQ(Table->Size, 0u);
  EXPECT_EQ(std::count_if(
                Image.CodePtrRelocSlots.begin(), Image.CodePtrRelocSlots.end(),
                [&](neverd::va_t Slot) {
                  return Slot >= Table->Addr && Slot < Table->Addr + 3u * 8u;
                }),
            3);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloRejectedUnsizedInteriorAnchorKeepsForeignTailCall) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_unsized_interior_anchor_foreign_callback");
  const neverd::Symbol *Table = Image.findSymbol(
      "jt_modulo_unsized_interior_anchor_foreign_callback_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  EXPECT_EQ(Table->Size, 0u);
  EXPECT_EQ(std::count_if(
                Image.CodePtrRelocSlots.begin(), Image.CodePtrRelocSlots.end(),
                [&](neverd::va_t Slot) {
                  return Slot >= Table->Addr && Slot < Table->Addr + 3u * 8u;
                }),
            3);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::RETURN));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundKeepsIndependentLinearRootsDistinct) {
  auto R = liftToLowIR(moduloDomainObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = lowFunctionBody(R.out, "jt_modulo_mixed_roots");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_TRUE(Body.find("INDIR_CALL") != std::string::npos ||
              Body.find("INDIR_BR") != std::string::npos)
      << Body;
  expectIndirectDispatchHasNoStaticSuccessors(Body);

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_modulo_mixed_roots");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(recoveredSwitchCount(LLVMBody), 0u) << LLVMBody;

  auto High = liftToHighIR(moduloDomainObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_modulo_mixed_roots");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(recoveredHighSwitchCount(HighBody), 0u) << HighBody;
}

TEST_F(JTE_X86_64, ModuloBoundRejectsSignedRemainderAsUnsignedDomain) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_signed_remainder_not_unsigned");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_modulo_signed_remainder_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            5);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_SREM));
  EXPECT_TRUE(Low.JumpTables.empty());
}

TEST_F(JTE_X86_64, ModuloBoundRejectsWrongUnsignedDivisionMagic) {
  auto Low = liftToLowIR(moduloDomainObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody = lowFunctionBody(Low.out, "jt_modulo_wrong_magic");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  expectIndirectDispatchHasNoStaticSuccessors(LowBody);

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_modulo_wrong_magic");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(recoveredSwitchCount(LLVMBody), 0u) << LLVMBody;

  auto High = liftToHighIR(moduloDomainObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_modulo_wrong_magic");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(recoveredHighSwitchCount(HighBody), 0u) << HighBody;
}

TEST_F(JTE_X86_64, ModuloBoundRejectsWrongUnsignedDivisionPostShift) {
  auto Low = liftToLowIR(moduloDomainObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_modulo_wrong_postshift");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  expectIndirectDispatchHasNoStaticSuccessors(LowBody);

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_modulo_wrong_postshift");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(recoveredSwitchCount(LLVMBody), 0u) << LLVMBody;

  auto High = liftToHighIR(moduloDomainObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_modulo_wrong_postshift");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(recoveredHighSwitchCount(HighBody), 0u) << HighBody;
}

TEST_F(JTE_X86_64, ModuloBoundAcceptsExactFactorizedSixBackMultiply) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("jt_modulo_factorized_six");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 6u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundChecksMaskedBackMultiply) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  for (const auto &[Name, Count] : {std::pair{"jt_modulo_masked_six", 6u},
                                    {"jt_modulo_masked_twelve", 12u},
                                    {"jt_modulo_masked_product", 6u},
                                    {"jt_modulo_masked_wrong_mask", 0u},
                                    {"jt_modulo_masked_wrong_magic", 0u},
                                    {"jt_modulo_masked_wrong_shift", 0u},
                                    {"jt_modulo_masked_wrong_factor", 0u}}) {
    SCOPED_TRACE(Name);
    const auto *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    const auto *Table = Image.findSymbol(std::string(Name) + "_table");
    ASSERT_NE(Table, nullptr);
    const unsigned PhysicalCount = Count == 12 ? 12 : 6;
    ASSERT_EQ(Table->Size, PhysicalCount * 8u);
    for (unsigned I = 0; I < PhysicalCount; ++I)
      ASSERT_EQ(Image.CodePtrRelocSlots.count(Table->Addr + I * 8), 1u);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(Image, Decoder, Function->Addr, Name);
    if (Count == 0) {
      EXPECT_TRUE(Low.JumpTables.empty());
    } else {
      EXPECT_EQ(Low.JumpTables.size(), 1u);
      if (!Low.JumpTables.empty())
        EXPECT_EQ(Low.JumpTables.front().Targets.size(), Count);
      EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    }
  }
}

TEST_F(JTE_X86_64, ModuloBoundAcceptsMaskedShiftFactorizedTwelve) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_factorized_twelve_masked_shift");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 12u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundAcceptsExactSixtyFourBitRemainder) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_u64_direct_remainder");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 5u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundAcceptsExactSixtyFourBitUnsignedDivision) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_u64_explicit_udiv");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 5u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, WideDivisionModuloKeepsHighDividendAndSignedness) {
  for (const bool ExplicitQuotient : {false, true})
    for (unsigned Mutation = 0; Mutation != 5; ++Mutation) {
      SCOPED_TRACE(ExplicitQuotient);
      SCOPED_TRACE(Mutation);
      auto Loaded = neverd::loadBinary(moduloDomainObj());
      ASSERT_TRUE(bool(Loaded)) << llvm::toString(Loaded.takeError());
      auto &Image = *Loaded;
      const auto *Function =
          Image.findSymbol(ExplicitQuotient ? "jt_modulo_u64_explicit_udiv"
                                            : "jt_modulo_u64_direct_remainder");
      ASSERT_NE(Function, nullptr);
      auto Segment = std::find_if(
          Image.Segments.begin(), Image.Segments.end(),
          [&](const auto &S) { return S.contains(Function->Addr); });
      ASSERT_NE(Segment, Image.Segments.end());
      const auto Begin = Segment->Data.begin() + Function->Addr - Segment->VA;
      const auto End = Begin + Function->Size;
      const std::array<uint8_t, 3> HighZero{0x48, 0x31, 0xd2};
      const std::array<uint8_t, 3> Divide{0x48, 0xf7, 0xf1};
      const std::array<uint8_t, 7> Divisor{0x48, 0xc7, 0xc1, 5, 0, 0, 0};
      const auto High =
          std::search(Begin, End, HighZero.begin(), HighZero.end());
      const auto Div = std::search(Begin, End, Divide.begin(), Divide.end());
      const auto N = std::search(Begin, End, Divisor.begin(), Divisor.end());
      ASSERT_NE(High, End);
      ASSERT_NE(Div, End);
      ASSERT_NE(N, End);
      if (Mutation == 1) {
        // mov rdx,rsi: the dividend's high half is unconstrained. URem still
        // fits its divisor on a successful divide, but x-(quotient*N) no
        // longer shares that complete dividend and must not borrow its proof.
        High[1] = 0x89;
        High[2] = 0xf2;
      }
      if (Mutation == 2)
        Div[2] = 0xf9; // IDIV cannot borrow the unsigned remainder theorem.
      if (Mutation == 3)
        N[3] = 0;
      if (Mutation == 4)
        N[3] = 6; // The five-slot storage cannot supply the larger domain.
      neverd::Decoder Decoder;
      ASSERT_TRUE(Decoder.init(Image));
      neverd::CFGBuilder Builder;
      const auto Low =
          Builder.build(Image, Decoder, Function->Addr, Function->Name);
      const bool Expected =
          Mutation == 0 || (Mutation == 1 && !ExplicitQuotient);
      EXPECT_EQ(Low.JumpTables.size(), Expected ? 1u : 0u);
      if (Expected) {
        EXPECT_EQ(Low.JumpTables.front().Targets.size(), 5u);
        EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
      }
    }
}

TEST_F(JTE_X86_64, ModuloBoundRejectsInexactFactorizedSixRecipes) {
  constexpr const char *Names[] = {
      "jt_modulo_factorized_six_wrong_factor",
      "jt_modulo_factorized_six_wrong_magic",
      "jt_modulo_factorized_six_wrong_postshift",
  };

  auto Low = liftToLowIR(moduloDomainObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  for (const char *Name : Names) {
    const std::string Body = lowFunctionBody(Low.out, Name);
    ASSERT_FALSE(Body.empty()) << Name << '\n' << Low.out;
    expectIndirectDispatchHasNoStaticSuccessors(Body);
  }

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  for (const char *Name : Names) {
    const std::string Body = llvmFunctionBody(LLVM.out, Name);
    ASSERT_FALSE(Body.empty()) << Name << '\n' << LLVM.out;
    EXPECT_EQ(recoveredSwitchCount(Body), 0u) << Body;
  }

  auto High = liftToHighIR(moduloDomainObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  for (const char *Name : Names) {
    const std::string Body = lowFunctionBody(High.out, Name);
    ASSERT_FALSE(Body.empty()) << Name << '\n' << High.out;
    EXPECT_EQ(recoveredHighSwitchCount(Body), 0u) << Body;
  }
}

TEST_F(JTE_X86_64, ModuloBoundAcceptsConstantShiftFactorizedTwelve) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_factorized_twelve_shift");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 12u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundRejectsInexactConstantShiftRecipes) {
  constexpr const char *Names[] = {
      "jt_modulo_factorized_twelve_wrong_shift",
      "jt_modulo_factorized_twelve_wrong_multiplier",
      "jt_modulo_factorized_twelve_wrong_width",
  };

  auto Low = liftToLowIR(moduloDomainObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  for (const char *Name : Names) {
    const std::string Body = lowFunctionBody(Low.out, Name);
    ASSERT_FALSE(Body.empty()) << Name << '\n' << Low.out;
    expectIndirectDispatchHasNoStaticSuccessors(Body);
  }

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  for (const char *Name : Names) {
    const std::string Body = llvmFunctionBody(LLVM.out, Name);
    ASSERT_FALSE(Body.empty()) << Name << '\n' << LLVM.out;
    EXPECT_EQ(recoveredSwitchCount(Body), 0u) << Body;
  }
}

TEST_F(JTE_X86_64,
       ModuloBoundAuthenticatesExactPreLoadAddAfterScaledDifference) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  auto Recover = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr) << Name;
    if (!Function)
      return neverd::LowFunc{};
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Ordered =
      Recover("jt_modulo_add_after_scaled_difference");
  ASSERT_EQ(Ordered.JumpTables.size(), 1u);
  EXPECT_EQ(Ordered.JumpTables.front().Targets.size(), 7u);

  const neverd::LowFunc Commuted =
      Recover("jt_modulo_add_after_scaled_difference_commuted");
  ASSERT_EQ(Commuted.JumpTables.size(), 1u);
  EXPECT_EQ(Commuted.JumpTables.front().Targets.size(), 7u);

  const neverd::LowFunc Foreign =
      Recover("jt_modulo_add_after_scaled_difference_foreign");
  EXPECT_TRUE(Foreign.JumpTables.empty())
      << "a quotient derived from a different dividend must remain only a "
         "failed modulus proposal";

  const neverd::LowFunc WrongCapacity =
      Recover("jt_modulo_add_after_scaled_difference_wrong_capacity");
  EXPECT_TRUE(WrongCapacity.JumpTables.empty())
      << "a five-slot relocation run cannot authorize a selector whose exact "
         "producer is remainder modulo seven";

  const neverd::LowFunc WidenMulhu = Recover("jt_modulo_widen_mulhu");
  ASSERT_EQ(WidenMulhu.JumpTables.size(), 1u)
      << "clang-21 mulq widen magic + lea*8/sub/add remainder must recover "
         "the seven-entry PIC table";
  EXPECT_EQ(WidenMulhu.JumpTables.front().Targets.size(), 7u);
  EXPECT_TRUE(WidenMulhu.UnsafeIndirectBranchAddresses.empty());

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  for (const char *Name : {
           "jt_modulo_add_after_scaled_difference_foreign",
           "jt_modulo_add_after_scaled_difference_wrong_capacity",
       }) {
    const std::string Body = llvmFunctionBody(LLVM.out, Name);
    ASSERT_FALSE(Body.empty()) << Name << "\n" << LLVM.out;
    EXPECT_EQ(recoveredSwitchCount(Body), 0u) << Name << "\n" << Body;
  }
}

TEST_F(JTE_X86_64, ModuloBoundFinalReplayRequiresReachableProducer) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_constant_selector_unreachable_rem");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_modulo_unreachable_rem_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            5)
      << "the regression requires five physical code-pointer slots";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  bool SawUnsignedRemainder = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      SawUnsignedRemainder |= Op.Opcode == neverd::NdOp::INT_REM;
  ASSERT_TRUE(SawUnsignedRemainder)
      << "the dead lexical block must still propose an unsigned remainder";
  EXPECT_TRUE(Low.JumpTables.empty())
      << "a literal selector must not borrow five cases from an unreachable "
         "INT_REM occurrence";
}

TEST_F(JTE_X86_64, ModuloBoundUsesCandidateLocalLeastFixedPoint) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  auto Build = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr) << Name;
    if (!Function)
      return neverd::LowFunc{};
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Positive =
      Build("jt_modulo_lfp_late_reachable_producer");
  size_t AddCount = 0;
  for (const neverd::LowBlock &Block : Positive.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      AddCount += Op.Opcode == neverd::NdOp::INT_ADD;
  ASSERT_GT(AddCount, 512u)
      << "the producer must sit beyond the flat proposal prefix";
  ASSERT_EQ(Positive.JumpTables.size(), 1u);
  EXPECT_EQ(Positive.JumpTables.front().Targets.size(), 5u);
  EXPECT_TRUE(Positive.UnsafeIndirectBranchAddresses.empty());

  const neverd::LowFunc Negative =
      Build("jt_modulo_lfp_rejects_self_bootstrap");
  EXPECT_TRUE(Negative.JumpTables.empty())
      << "a producer in an unauthorized case must not open its own edge";
  EXPECT_TRUE(lowFunctionHasOpcode(Negative, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Negative, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Negative.EverPublishedJumpTableBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundRejectsLateInteriorPredecessor) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_lfp_rejects_late_interior_predecessor");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc InteriorPredecessor =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(InteriorPredecessor.JumpTables.empty())
      << "a late candidate edge entering the middle of a producer must "
         "invalidate its exact modulo recipe at fixed-point closure";
  EXPECT_TRUE(
      InteriorPredecessor.EverPublishedJumpTableBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundRejectsLateSelectorEscape) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_lfp_rejects_late_selector_escape");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty())
      << "a valid modulo producer cannot hide an authorized case that "
         "writes an out-of-domain selector";
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.EverPublishedJumpTableBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundDecodesTargetsBeforeFixedPointPublication) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_lfp_rejects_undecoded_late_escape");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_modulo_lfp_relative_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 4u);

  const size_t AbsoluteCodePointers = std::count_if(
      Image.CodePtrRelocSlots.begin(), Image.CodePtrRelocSlots.end(),
      [&](neverd::va_t Slot) {
        return Slot >= Table->Addr && Slot < Table->Addr + Table->Size;
      });
  ASSERT_EQ(AbsoluteCodePointers, 0u)
      << "case destinations must not be decoded as address-taken roots";
  const size_t RelativeCodeSlots = std::count_if(
      Image.RelCodeRelocSlots.begin(), Image.RelCodeRelocSlots.end(),
      [&](neverd::va_t Slot) {
        return Slot >= Table->Addr && Slot < Table->Addr + Table->Size;
      });
  ASSERT_EQ(RelativeCodeSlots, 5u)
      << "the graph-growth regression requires an exact physical capacity";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty())
      << "a closed numeric domain cannot publish before every authorized "
         "destination has entered the immutable resolver graph";
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.EverPublishedJumpTableBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloBoundGrowsRelativeTargetsBeforePublication) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_lfp_relative_entry_positive");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_modulo_lfp_relative_positive_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 4u);
  ASSERT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            0u);
  ASSERT_EQ(std::count_if(Image.RelCodeRelocSlots.begin(),
                          Image.RelCodeRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            5u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_EQ(Builder.maxCandidateFixedPointExplorationTargetCountForTesting(),
            5u)
      << "stable modulo replay must retain one canonical edge per target";
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 5u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ModuloProvisionalQueueCanonicalizesDuplicateDestinations) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_lfp_relative_duplicate_targets");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_modulo_lfp_relative_duplicate_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 4u);
  ASSERT_EQ(std::count_if(Image.RelCodeRelocSlots.begin(),
                          Image.RelCodeRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            5u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_EQ(Builder.maxCandidateFixedPointExplorationTargetCountForTesting(),
            3u)
      << "five physical coordinates name only three provisional CFG edges";
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const std::vector<neverd::va_t> &PublishedTargets =
      Low.JumpTables.front().Targets;
  ASSERT_EQ(PublishedTargets.size(), 5u)
      << "edge canonicalization must not collapse runtime coordinates";
  EXPECT_NE(PublishedTargets[0], PublishedTargets[1]);
  EXPECT_EQ(PublishedTargets[1], PublishedTargets[2]);
  EXPECT_NE(PublishedTargets[1], PublishedTargets[3]);
  EXPECT_EQ(PublishedTargets[3], PublishedTargets[4]);
  EXPECT_NE(PublishedTargets[0], PublishedTargets[3]);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64,
       ModuloFixedPointEvidenceBudgetExhaustionIsTransactionalAndOpaque) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_lfp_relative_entry_positive");
  ASSERT_NE(Function, nullptr);

  auto BuildWithBudget = [&](std::optional<size_t> Budget,
                             bool *HasPendingExploration = nullptr) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    if (HasPendingExploration)
      *HasPendingExploration =
          Builder.hasMaskFixedPointExplorationTargetsForTesting();
    return Low;
  };
  auto Recovered = [](const neverd::LowFunc &Low) {
    return Low.JumpTables.size() == 1u &&
           Low.JumpTables.front().Targets.size() == 5u;
  };

  const neverd::LowFunc Full = BuildWithBudget(std::nullopt);
  ASSERT_TRUE(Recovered(Full));
  const neverd::va_t Branch = Full.JumpTables.front().InsnAddr;

  bool ZeroHasPendingExploration = true;
  const neverd::LowFunc ZeroBudget =
      BuildWithBudget(size_t{0}, &ZeroHasPendingExploration);
  EXPECT_TRUE(ZeroBudget.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(ZeroBudget, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(ZeroBudget, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(ZeroBudget.UnsafeIndirectBranchAddresses.count(Branch), 1u);
  EXPECT_FALSE(ZeroHasPendingExploration)
      << "zero budget must not retain provisional modulo targets";

  size_t Lo = 1;
  size_t Hi = neverd::limits::kMaxJumpTableMaskFixedPointEvidenceWork;
  while (Lo < Hi) {
    const size_t Mid = Lo + (Hi - Lo) / 2;
    if (Recovered(BuildWithBudget(Mid)))
      Hi = Mid;
    else
      Lo = Mid + 1;
  }
  const size_t MinimumSuccessfulBudget = Lo;
  ASSERT_GT(MinimumSuccessfulBudget, 1u);
  EXPECT_TRUE(Recovered(BuildWithBudget(MinimumSuccessfulBudget)));

  bool HasPendingExploration = true;
  const neverd::LowFunc Exhausted =
      BuildWithBudget(MinimumSuccessfulBudget - 1, &HasPendingExploration);
  EXPECT_TRUE(Exhausted.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Exhausted.UnsafeIndirectBranchAddresses.count(Branch), 1u);
  EXPECT_FALSE(HasPendingExploration)
      << "budget exhaustion must roll back provisional modulo targets";
}

TEST_F(JTE_X86_64, ModuloBoundSharedDAGStaysWithinEvidenceBudget) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_shared_dag_budget");
  const neverd::Symbol *Table = Image.findSymbol("jt_modulo_shared_dag_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 8u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  size_t AddCount = 0;
  size_t UnsignedRemainderCount = 0;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      AddCount += Op.Opcode == neverd::NdOp::INT_ADD;
      UnsignedRemainderCount += Op.Opcode == neverd::NdOp::INT_REM;
    }
  ASSERT_GE(AddCount, 12u)
      << "the regression requires the shared doubling proposal DAG";
  ASSERT_GE(UnsignedRemainderCount, 2u)
      << "the regression requires an unrelated exact large modulus before "
         "the real small producer";
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 5u);
}

TEST(JumpTableProofPointTest, AnyDuplicateOccurrenceIsPermanentlyAmbiguous) {
  std::map<neverd::detail::JumpTableProofPoint,
           neverd::detail::JumpTableProofLocation>
      Unique;
  std::set<neverd::detail::JumpTableProofPoint> Ambiguous;
  const neverd::detail::JumpTableProofPoint Point{0x1234, 2};

  EXPECT_TRUE(neverd::detail::recordUniqueJumpTableProofPoint(
      Unique, Ambiguous, Point, {/*Block=*/1, /*Op=*/3}));
  ASSERT_EQ(Unique.count(Point), 1u);
  EXPECT_TRUE(Ambiguous.empty());

  EXPECT_FALSE(neverd::detail::recordUniqueJumpTableProofPoint(
      Unique, Ambiguous, Point, {/*Block=*/1, /*Op=*/4}));
  EXPECT_EQ(Unique.count(Point), 0u);
  EXPECT_EQ(Ambiguous.count(Point), 1u);

  EXPECT_FALSE(neverd::detail::recordUniqueJumpTableProofPoint(
      Unique, Ambiguous, Point, {/*Block=*/2, /*Op=*/0}));
  EXPECT_EQ(Unique.count(Point), 0u)
      << "a third insertion must not resurrect a last-wins proof point";
}

TEST_F(JTE_X86_64, ModuloBoundProbesCompactCandidatesIndependently) {
  auto ImageOrErr = neverd::loadBinary(moduloDomainObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_modulo_compact_probe_isolated");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_modulo_compact_probe_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 4u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            0)
      << "the compact-table regression requires no relocation capacity";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  size_t UnsignedRemainderCount = 0;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      UnsignedRemainderCount += Op.Opcode == neverd::NdOp::INT_REM;
  ASSERT_GE(UnsignedRemainderCount, 2u)
      << "the fixture requires exact `% 5` and `% 7` proposals";
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 5u);
}

TEST_F(JTE_X86_64, GuardDomainReplaysAfterForeignRootIsRestored) {
  auto Low = liftToLowIR(moduloDomainObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_guard_domain_replays_after_root_restore");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  expectIndirectDispatchHasNoStaticSuccessors(LowBody);

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_guard_domain_replays_after_root_restore");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(recoveredSwitchCount(LLVMBody), 0u) << LLVMBody;

  auto High = liftToHighIR(moduloDomainObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_guard_domain_replays_after_root_restore");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(recoveredHighSwitchCount(HighBody), 0u) << HighBody;
}

TEST_F(JTE_X86_64,
       AbsoluteRelocationCapacityDoesNotAuthenticateRawIndexDomain) {
  auto Low = liftToLowIR(moduloDomainObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_raw_absolute_capacity");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  expectIndirectDispatchHasNoStaticSuccessors(LowBody);

  auto LLVM = liftToLLVMIRUnopt(moduloDomainObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_raw_absolute_capacity");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(recoveredSwitchCount(LLVMBody), 0u) << LLVMBody;

  auto High = liftToHighIR(moduloDomainObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_raw_absolute_capacity");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(recoveredHighSwitchCount(HighBody), 0u) << HighBody;
}

TEST_F(JTE_X86_64,
       RelativeRelocationCapacityDoesNotAuthenticateRawIndexDomain) {
  auto Low = liftToLowIR(rawRelativeDomainObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_raw_relative_capacity");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  expectIndirectDispatchHasNoStaticSuccessors(LowBody);

  // No table is proved: a dispatch by value on the labels the slots name,
  // whose default traps, is the only switch either route may print.
  auto High = liftToHighIR(rawRelativeDomainObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_raw_relative_capacity");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(recoveredHighSwitchCount(HighBody), 0u) << HighBody;

  // The LLVM backend may conservatively reject the unresolved relocatable
  // target instead of materializing an opaque indirect tail call.  Either
  // outcome is fail-closed, but neither may synthesize a table's switch.
  auto LLVM = liftToLLVMIRUnopt(rawRelativeDomainObj());
  if (LLVM.exitCode == 0) {
    const std::string LLVMBody =
        llvmFunctionBody(LLVM.out, "jt_raw_relative_capacity");
    ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
    EXPECT_EQ(recoveredSwitchCount(LLVMBody), 0u) << LLVMBody;
  } else {
    EXPECT_NE(LLVM.err.find("refusing stale-address fallback"),
              std::string::npos)
        << LLVM.err;
    EXPECT_EQ(recoveredSwitchCount(LLVM.out), 0u) << LLVM.out;
  }
}

TEST_F(JTE_X86_64, MaskBoundUsesExactPreLoadValueLifetime) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body =
      lowFunctionBody(R.out, "jt_identity_postload_mask_lifetime");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x834:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x835:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x836:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x837:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, MaskBoundAcceptsDenseBoundedMerge) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_dense_bounded_merge");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 4u);
  EXPECT_EQ(Low.JumpTables.front().CaseLabels,
            (std::vector<int64_t>{0, 1, 2, 3}));
}

TEST_F(JTE_X86_64, MaskBoundReplaysTightenedDenseMerge) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_guard5_mask4_dense_merge");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 4u);
  EXPECT_EQ(Low.JumpTables.front().CaseLabels,
            (std::vector<int64_t>{0, 1, 2, 3}));
}

TEST_F(JTE_X86_64, DeadMaskDependencyDoesNotOverrideModuloDomain) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_dead_mask_dependency_mod5");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_dead_mask_dependency_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 32u * 4u);
  EXPECT_EQ(std::count_if(Image.RelCodeRelocSlots.begin(),
                          Image.RelCodeRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            32)
      << "the regression requires one continuous 32-slot relocation run";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  bool SawMask31 = false;
  bool SawMultiplyByZero = false;
  bool SawRemainder = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      auto HasScalar = [&](uint64_t Value) {
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isConst() && Op.Inputs[I].Offset == Value)
            return true;
        return false;
      };
      SawMask31 |= Op.Opcode == neverd::NdOp::INT_AND && HasScalar(31);
      SawMultiplyByZero |= Op.Opcode == neverd::NdOp::INT_MULT && HasScalar(0);
      SawRemainder |= Op.Opcode == neverd::NdOp::INT_REM;
    }
  ASSERT_TRUE(SawMask31);
  ASSERT_TRUE(SawMultiplyByZero);
  ASSERT_TRUE(SawRemainder);

  ASSERT_LE(Low.JumpTables.size(), 1u);
  if (!Low.JumpTables.empty()) {
    EXPECT_EQ(Low.JumpTables.front().Targets.size(), 5u)
        << "x&31 is erased by multiplication by zero and cannot widen the "
           "authenticated modulo domain";
    EXPECT_EQ(Low.JumpTables.front().CaseLabels,
              (std::vector<int64_t>{0, 1, 2, 3, 4}));
  }
}

TEST_F(JTE_X86_64, MaskBoundDistinguishesStackPointerEpochs) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_frame_epoch_mask");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x898:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x899:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x8F4:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x8F9:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, MaskBoundAuthenticatesOffsetTransform) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_mask_offset");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0x961:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0x968:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x9C3:4"), std::string::npos) << Body;
}

// The mask-bound rejections below prove no table: each jump stays a branch
// and dispatches by value on the labels its table's slots name, since its
// index may reach any of them.
TEST_F(JTE_X86_64, MaskBoundRejectsUnprovedNegativeOffsetDomain) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_mask_negative_offset");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  expectDispatchByValue(Body);
}

TEST_F(JTE_X86_64, MaskBoundClosesMultipleCheckedOffsets) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_mask_double_offset");
  ASSERT_FALSE(Body.empty()) << R.out;
  // `(x & 3) + 1 + 1` reaches slots 2..5 only.  Do not require the two
  // unreachable prefix slots merely because they are readable table bytes.
  EXPECT_EQ(Body.find("cst:0xA28:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0xA29:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xA2A:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xA2D:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0xA8B:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, MaskBoundRejectsUnknownOffsetDependency) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_mask_unknown_offset");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  expectDispatchByValue(Body);
}

TEST_F(JTE_X86_64, MaskBoundRejectsRuntimeMaskDependency) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_runtime_mask");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  expectDispatchByValue(Body);
}

TEST_F(JTE_X86_64, MaskBoundRejectsNarrowArithmeticWrap) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_mask_byte_wrap");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  expectDispatchByValue(Body);
}

TEST_F(JTE_X86_64, MaskBoundPreservesPartialRegisterDependencies) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_mask_partial_wide");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  expectDispatchByValue(Body);
}

TEST_F(JTE_X86_64, MaskBoundIntersectsNestedMaskDomains) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body =
      lowFunctionBody(R.out, "jt_identity_nested_mask_intersection");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("cst:0xC1C:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xC1D:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0xC78:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0xC7D:4"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, MaskBoundIntersectsTranslatedNestedMergeDomains) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_nested_mask_offset_merge");
  ASSERT_NE(Function, nullptr);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  ASSERT_EQ(Low.JumpTables.size(), 1u);
  ASSERT_EQ(Low.JumpTables.front().Targets.size(), 2u);
  EXPECT_EQ(Low.JumpTables.front().CaseLabels, (std::vector<int64_t>{1, 2}));
}

TEST_F(JTE_X86_64, MaskRawDenseNestedPreciseReplayFailsClosed) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_nested_mask_offset_merge");
  ASSERT_NE(Function, nullptr);

  auto BuildWithBudget = [&](std::optional<size_t> Budget) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };

  const neverd::LowFunc Full = BuildWithBudget(std::nullopt);
  ASSERT_EQ(Full.JumpTables.size(), 1u);
  ASSERT_EQ(Full.JumpTables.front().Targets.size(), 2u);
  const neverd::va_t Branch = Full.JumpTables.front().InsnAddr;

  // The capacity-shaped outer mask schedules an eight-slot raw batch, while
  // the nested translated mask proves only cases {1,2}.  Sweep bounded
  // allowances across the raw-to-precise handoff: an unfinished precise replay
  // may remain opaque or eventually recover the exact two cases, but must never
  // fall through and publish the outer eight-slot capacity.  Restoring the old
  // Bounds.cpp fallthrough after a failed/incomplete precise replay makes an
  // intermediate allowance publish eight targets and turns this test RED.
  constexpr size_t Budgets[] = {
      8192,
      16384,
      32768,
      65536,
      131072,
      262144,
      neverd::limits::kMaxJumpTableMaskFixedPointEvidenceWork};
  bool SawOpaque = false;
  bool SawExact = false;
  for (size_t Budget : Budgets) {
    SCOPED_TRACE(::testing::Message() << "budget=" << Budget);
    const neverd::LowFunc Low = BuildWithBudget(Budget);
    if (Low.JumpTables.empty()) {
      SawOpaque = true;
      EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
      EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
      EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(Branch), 1u);
      continue;
    }

    ASSERT_EQ(Low.JumpTables.size(), 1u) << "budget=" << Budget;
    EXPECT_EQ(Low.JumpTables.front().Targets.size(), 2u)
        << "raw capacity widened a failed precise replay; budget=" << Budget;
    EXPECT_EQ(Low.JumpTables.front().CaseLabels, (std::vector<int64_t>{1, 2}))
        << "budget=" << Budget;
    SawExact = true;
  }
  EXPECT_TRUE(SawOpaque)
      << "the sweep must cross an incomplete precise-replay boundary";
  EXPECT_TRUE(SawExact)
      << "the largest allowance must recover the exact domain";
}

TEST_F(JTE_X86_64,
       MaskFixedPointEvidenceBudgetExhaustionIsTransactionalAndOpaque) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_nested_mask_offset_merge");
  ASSERT_NE(Function, nullptr);

  auto BuildWithBudget = [&](std::optional<size_t> Budget,
                             bool *HasPendingExploration = nullptr) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    Builder.setMaskFixedPointEvidenceBudgetForTesting(Budget);
    neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    if (HasPendingExploration)
      *HasPendingExploration =
          Builder.hasMaskFixedPointExplorationTargetsForTesting();
    return Low;
  };

  const neverd::LowFunc Full = BuildWithBudget(std::nullopt);
  ASSERT_EQ(Full.JumpTables.size(), 1u);
  const neverd::va_t Branch = Full.JumpTables.front().InsnAddr;

  // This allowance pays the physical-prefix/seed/core work and recovers the
  // table if resolver-graph charging is removed.  With complete accounting it
  // is exhausted inside graph/value evidence, so this locks the transactional
  // fail-closed boundary instead of failing before the code under test runs.
  bool HasPendingExploration = true;
  const neverd::LowFunc Exhausted =
      BuildWithBudget(size_t{8192}, &HasPendingExploration);
  EXPECT_TRUE(Exhausted.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Exhausted.UnsafeIndirectBranchAddresses.count(Branch), 1u);
  EXPECT_FALSE(HasPendingExploration)
      << "budget exhaustion must not retain provisional case targets";
}

TEST_F(JTE_X86_64, MaskFixedPointRejectsSelfBootstrappedCaseMasks) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_fp_self_bootstrap");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_mask_fp_self_bootstrap_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 8u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            8)
      << "the regression requires eight physical code-pointer slots";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  bool SawMask7 = false;
  const neverd::LowBlock *Dispatch = nullptr;
  neverd::va_t DispatchAddr = neverd::InvalidVA;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      if (Op.Opcode == neverd::NdOp::INT_AND)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          SawMask7 |= Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 7;
      if (Op.Opcode == neverd::NdOp::INDIR_BR) {
        ASSERT_EQ(Dispatch, nullptr)
            << "the fixture must contain one indirect dispatch";
        Dispatch = &Block;
        DispatchAddr = Op.Addr;
      }
    }
  ASSERT_TRUE(SawMask7)
      << "the case-local x&7 producer must be present in LowIR";
  ASSERT_NE(Dispatch, nullptr);
  EXPECT_TRUE(hasNoProvedSuccessor(Low, *Dispatch));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(DispatchAddr), 1u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.JumpTables.empty());
}

TEST_F(JTE_X86_64, MaskFixedPointRejectsLateOutOfDomainSelector) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_fp_late_escape");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_mask_fp_late_escape_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 8u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            8)
      << "the regression requires eight physical code-pointer slots";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  bool SawMask7 = false;
  bool SawLiteral15 = false;
  const neverd::LowBlock *Dispatch = nullptr;
  neverd::va_t DispatchAddr = neverd::InvalidVA;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      if (Op.Opcode == neverd::NdOp::INT_AND)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          SawMask7 |= Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 7;
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        SawLiteral15 |= Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 15;
      if (Op.Opcode == neverd::NdOp::INDIR_BR) {
        ASSERT_EQ(Dispatch, nullptr)
            << "the fixture must contain one indirect dispatch";
        Dispatch = &Block;
        DispatchAddr = Op.Addr;
      }
    }
  ASSERT_TRUE(SawMask7) << "case zero must expose the eight-value mask domain";
  ASSERT_TRUE(SawLiteral15)
      << "case seven must expose the late out-of-domain selector";
  ASSERT_NE(Dispatch, nullptr);
  EXPECT_TRUE(hasNoProvedSuccessor(Low, *Dispatch));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(DispatchAddr), 1u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.JumpTables.empty());
}

TEST_F(JTE_X86_64, MaskFixedPointReplaysCompleteEntryDomain) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_fp_entry_bound_late_escape");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_mask_fp_entry_bound_late_escape_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 8u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            8)
      << "the regression requires eight physical code-pointer slots";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  bool SawMask7 = false;
  bool SawLiteral15 = false;
  const neverd::LowBlock *Dispatch = nullptr;
  neverd::va_t DispatchAddr = neverd::InvalidVA;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      if (Op.Opcode == neverd::NdOp::INT_AND)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          SawMask7 |= Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 7;
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        SawLiteral15 |= Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 15;
      if (Op.Opcode == neverd::NdOp::INDIR_BR) {
        ASSERT_EQ(Dispatch, nullptr)
            << "the fixture must contain one indirect dispatch";
        Dispatch = &Block;
        DispatchAddr = Op.Addr;
      }
    }
  ASSERT_TRUE(SawMask7) << "entry must expose the initial eight-value domain";
  ASSERT_TRUE(SawLiteral15)
      << "case seven must expose the post-edge out-of-domain selector";
  ASSERT_NE(Dispatch, nullptr);
  EXPECT_TRUE(hasNoProvedSuccessor(Low, *Dispatch));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(DispatchAddr), 1u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.JumpTables.empty());
}

TEST_F(JTE_X86_64, MaskFixedPointRejectsPrescaledBackedgeWidening) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_fp_prescaled_late_escape");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_mask_fp_prescaled_late_escape_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 8u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            8)
      << "the regression requires eight physical code-pointer slots";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  bool SawMask56 = false;
  bool SawLiteral120 = false;
  const neverd::LowBlock *Dispatch = nullptr;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      if (Op.Opcode == neverd::NdOp::INT_AND)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          SawMask56 |= Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 56;
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        SawLiteral120 |= Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 120;
      if (Op.Opcode == neverd::NdOp::INDIR_BR) {
        ASSERT_EQ(Dispatch, nullptr)
            << "the fixture must contain one indirect dispatch";
        Dispatch = &Block;
      }
    }
  ASSERT_TRUE(SawMask56)
      << "entry must expose the initial pre-scaled eight-value domain";
  ASSERT_TRUE(SawLiteral120)
      << "case seven must expose the widened pre-scaled selector";
  EXPECT_TRUE(Low.JumpTables.empty());
  // The table holds this function's own labels, and case seven enters the
  // dispatch from a label no proof follows, so the jump is no tail call: no
  // table proves its successors.
  ASSERT_NE(Dispatch, nullptr);
  EXPECT_TRUE(hasNoProvedSuccessor(Low, *Dispatch));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_X86_64,
       SiblingCandidatesPublishFromOneStageSnapshotWithOwnOccurrences) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  struct ExpectedSibling {
    const char *BeginName;
    const char *EndName;
  };

  auto CheckLayout = [&](const char *FunctionName, const char *TableName,
                         const std::vector<const char *> &TargetNames,
                         const std::vector<ExpectedSibling> &AddressOrder) {
    const neverd::Symbol *Function = Image.findSymbol(FunctionName);
    const neverd::Symbol *Table = Image.findSymbol(TableName);
    ASSERT_NE(Function, nullptr) << FunctionName;
    ASSERT_NE(Table, nullptr) << TableName;
    ASSERT_EQ(TargetNames.size(), 4u);
    ASSERT_EQ(AddressOrder.size(), 5u);

    std::vector<const neverd::Symbol *> Targets;
    for (const char *TargetName : TargetNames) {
      const neverd::Symbol *Target = Image.findSymbol(TargetName);
      ASSERT_NE(Target, nullptr) << TargetName;
      Targets.push_back(Target);
    }

    std::vector<const neverd::Symbol *> Begins;
    std::vector<const neverd::Symbol *> Ends;
    for (const ExpectedSibling &Expected : AddressOrder) {
      const neverd::Symbol *Begin = Image.findSymbol(Expected.BeginName);
      const neverd::Symbol *End = Image.findSymbol(Expected.EndName);
      ASSERT_NE(Begin, nullptr) << Expected.BeginName;
      ASSERT_NE(End, nullptr) << Expected.EndName;
      ASSERT_LT(Begin->Addr, End->Addr);
      if (!Ends.empty())
        ASSERT_LE(Ends.back()->Addr, Begin->Addr)
            << "the mirror must reverse only the sibling address order";
      Begins.push_back(Begin);
      Ends.push_back(End);
    }

    ASSERT_EQ(Table->Size, 4u * 8u);
    EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                            Image.CodePtrRelocSlots.end(),
                            [&](neverd::va_t Slot) {
                              return Slot >= Table->Addr &&
                                     Slot < Table->Addr + Table->Size;
                            }),
              4)
        << "the fixture requires four conditional code-root relocations";

    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    ASSERT_EQ(Low.JumpTables.size(), AddressOrder.size())
        << FunctionName
        << " must publish the entry and all four cyclic siblings as one "
           "stage batch";
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL))
        << "a lost sibling must not be reclassified as an indirect tail call";
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty())
        << "every cyclic sibling has a complete four-value domain";

    auto FindIn = [&](const neverd::Symbol &Begin,
                      const neverd::Symbol &End) -> const neverd::JumpTable * {
      const neverd::JumpTable *Found = nullptr;
      for (const neverd::JumpTable &JT : Low.JumpTables) {
        if (JT.InsnAddr < Begin.Addr || JT.InsnAddr >= End.Addr)
          continue;
        if (Found)
          return nullptr;
        Found = &JT;
      }
      return Found;
    };

    std::set<std::pair<neverd::va_t, int>> SelectorOccurrences;
    std::set<std::pair<neverd::va_t, int>> LoadOccurrences;
    std::set<const neverd::JumpTable *> SeenTables;
    for (size_t I = 0; I < AddressOrder.size(); ++I) {
      const ExpectedSibling &Expected = AddressOrder[I];
      const neverd::Symbol &Begin = *Begins[I];
      const neverd::Symbol &End = *Ends[I];
      const neverd::JumpTable *JT = FindIn(Begin, End);
      ASSERT_NE(JT, nullptr) << Expected.BeginName;
      ASSERT_TRUE(SeenTables.insert(JT).second)
          << "one branch cannot stand in for a sibling candidate";

      EXPECT_EQ(JT->BaseAddr, Table->Addr);
      EXPECT_TRUE(JT->HasBaseAddr);
      ASSERT_EQ(JT->Targets.size(), Targets.size())
          << "every sibling must publish its own complete four-value domain";
      for (const neverd::Symbol *Target : Targets)
        EXPECT_EQ(
            std::count(JT->Targets.begin(), JT->Targets.end(), Target->Addr), 1)
            << "the candidate graph must retain every sibling consumer";

      ASSERT_EQ(JT->SelectorUseRefs.size(), 1u)
          << "a sibling JumpTableInfo must not import the other branch's "
             "selector alternatives";
      const neverd::JumpTableSelectorUseRef &Selector =
          JT->SelectorUseRefs.front();
      EXPECT_GE(Selector.Addr, Begin.Addr);
      EXPECT_LT(Selector.Addr, End.Addr)
          << "selector occurrence escaped its owning sibling";
      EXPECT_NE(findExactLowOp(Low, Selector.Addr, Selector.Seq,
                               Selector.ExpectedOpcode),
                nullptr);
      EXPECT_TRUE(
          SelectorOccurrences.insert({Selector.Addr, Selector.Seq}).second)
          << "numeric register equality is not exact occurrence identity";

      ASSERT_EQ(JT->AuthenticatedTableLoads.size(), 1u)
          << "a sibling JumpTableInfo must retain only its own table LOAD";
      const neverd::JumpTableOpOccurrence &Load =
          JT->AuthenticatedTableLoads.front();
      EXPECT_GE(Load.Addr, Begin.Addr);
      EXPECT_LT(Load.Addr, End.Addr)
          << "authenticated LOAD occurrence escaped its owning sibling";
      EXPECT_NE(findExactLowOp(Low, Load.Addr, Load.Seq, neverd::NdOp::LOAD),
                nullptr);
      EXPECT_TRUE(LoadOccurrences.insert({Load.Addr, Load.Seq}).second)
          << "shared storage does not make sibling LOAD occurrences aliases";
    }
  };

  CheckLayout(
      "jt_identity_sibling_snapshot_narrow_first",
      "jt_identity_sibling_nf_table",
      {"jt_identity_sibling_nf_t0_begin", "jt_identity_sibling_nf_t1_begin",
       "jt_identity_sibling_nf_t2_begin", "jt_identity_sibling_nf_t3_begin"},
      {{"jt_identity_sibling_nf_entry_begin",
        "jt_identity_sibling_nf_entry_end"},
       {"jt_identity_sibling_nf_t0_begin", "jt_identity_sibling_nf_t0_end"},
       {"jt_identity_sibling_nf_t1_begin", "jt_identity_sibling_nf_t1_end"},
       {"jt_identity_sibling_nf_t2_begin", "jt_identity_sibling_nf_t2_end"},
       {"jt_identity_sibling_nf_t3_begin", "jt_identity_sibling_nf_t3_end"}});
  CheckLayout(
      "jt_identity_sibling_snapshot_wide_first", "jt_identity_sibling_wf_table",
      {"jt_identity_sibling_wf_t0_begin", "jt_identity_sibling_wf_t1_begin",
       "jt_identity_sibling_wf_t2_begin", "jt_identity_sibling_wf_t3_begin"},
      {{"jt_identity_sibling_wf_entry_begin",
        "jt_identity_sibling_wf_entry_end"},
       {"jt_identity_sibling_wf_t3_begin", "jt_identity_sibling_wf_t3_end"},
       {"jt_identity_sibling_wf_t2_begin", "jt_identity_sibling_wf_t2_end"},
       {"jt_identity_sibling_wf_t1_begin", "jt_identity_sibling_wf_t1_end"},
       {"jt_identity_sibling_wf_t0_begin", "jt_identity_sibling_wf_t0_end"}});
}

TEST_F(JTE_X86_64, MaskDomainMustFitAuthenticatedPhysicalStorage) {
  auto R = liftToLowIR(identityCfgLaneObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "jt_identity_mask_exceeds_storage");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
}

TEST_F(JTE_X86_64, MaskDomainCannotTrustCallablePhysicalPrefix) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_exceeds_callback_storage");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_mask_exceeds_callback_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 8u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            4);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.size(), 1u);
}

TEST_F(JTE_X86_64, NonContiguousMaskPreservesPhysicalSlotCoordinates) {
  auto R = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body =
      llvmFunctionBody(R.out, "jt_identity_mask_equal_bound_coordinate");
  ASSERT_FALSE(Body.empty()) << R.out;
  const size_t Case2 = Body.find("i64 2, label %");
  ASSERT_NE(Case2, std::string::npos) << Body;
  const size_t BlockBegin = Body.find('%', Case2);
  const size_t BlockEnd = Body.find_first_of(" \r\n", BlockBegin);
  ASSERT_NE(BlockBegin, std::string::npos) << Body;
  ASSERT_NE(BlockEnd, std::string::npos) << Body;
  const std::string Case2Block =
      Body.substr(BlockBegin + 1, BlockEnd - BlockBegin - 1);
  const size_t Label = Body.find("\n" + Case2Block + ":");
  ASSERT_NE(Label, std::string::npos) << Body;
  const std::string CaseBody =
      Body.substr(Label, Body.find("\n\n", Label + 1) - Label);
  EXPECT_TRUE(CaseBody.find("trunc i64 3302 to i32") != std::string::npos ||
              CaseBody.find("ret i32 3302") != std::string::npos)
      << "selector 2 must route to physical slot 2, not compressed slot 1:\n"
      << CaseBody;
  EXPECT_EQ(CaseBody.find("3301"), std::string::npos) << CaseBody;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 60)) << Body;
}

TEST_F(JTE_X86_64, SparseMaskDoesNotOwnIndependentRelocationGap) {
  auto Low = liftToLowIR(maskEqualBoundObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_identity_sparse_mask_gap_root");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("cst:0xD48:4"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("cst:0xD4A:4"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("cst:0xDAB:4"), std::string::npos)
      << "the relocation in physical gap slot 1 must remain an independent "
         "code root:\n"
      << LowBody;

  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_identity_sparse_mask_gap_root");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  const bool HasExactSwitch =
      (LLVMBody.find("i64 0, label %") != std::string::npos &&
       LLVMBody.find("i64 2, label %") != std::string::npos) ||
      (LLVMBody.find("i32 0, label %") != std::string::npos &&
       LLVMBody.find("i32 2, label %") != std::string::npos);
  const bool HasEquivalentFoldedSelect =
      LLVMBody.find("or disjoint i32 %and, 3400") != std::string::npos;
  EXPECT_TRUE(HasExactSwitch || HasEquivalentFoldedSelect) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("i64 1, label %"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("i32 1, label %"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVM.out.find("__nd_codeptr_"), std::string::npos)
      << "the independent relocation gap must remain in the code-pointer "
         "mirror:\n"
      << LLVM.out;
  EXPECT_NE(LLVM.out.find("blockaddress(@jt_identity_sparse_mask_gap_root"),
            std::string::npos)
      << "the independently referenced gap target must stay relocatable:\n"
      << LLVM.out;
}

TEST_F(JTE_X86_64, SparseMaskPreservesUnclassifiedExecutableRelocation) {
  auto Low = liftToLowIR(maskEqualBoundObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string Body =
      lowFunctionBody(Low.out, "jt_identity_sparse_mask_dead_consumer");
  ASSERT_FALSE(Body.empty()) << Low.out;
  EXPECT_NE(Body.find("cst:0xDAC:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xDAE:4"), std::string::npos) << Body;
  EXPECT_NE(Body.find("cst:0xE0F:4"), std::string::npos)
      << "an unexplored relocation in executable bytes is indistinguishable "
         "from inline data and must be preserved:\n"
      << Body;

  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_identity_sparse_mask_dead_consumer");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 0)) << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 2)) << LLVMBody;
  EXPECT_FALSE(llvmHasSwitchCase(LLVMBody, 1)) << LLVMBody;

  const size_t GapValue = LLVMBody.find("3599");
  ASSERT_NE(GapValue, std::string::npos) << LLVMBody;
  const size_t GapBlockLine = LLVMBody.rfind("\nbb_", GapValue);
  ASSERT_NE(GapBlockLine, std::string::npos) << LLVMBody;
  const size_t GapBlockEnd = LLVMBody.find(':', GapBlockLine + 1);
  ASSERT_NE(GapBlockEnd, std::string::npos) << LLVMBody;
  const std::string GapBlock =
      LLVMBody.substr(GapBlockLine + 1, GapBlockEnd - GapBlockLine - 1);
  EXPECT_NE(
      LLVM.out.find("blockaddress(@jt_identity_sparse_mask_dead_consumer, %" +
                    GapBlock + ")"),
      std::string::npos)
      << "the exact 3599 gap target must remain in the relocation mirror:\n"
      << LLVM.out;
}

TEST_F(JTE_X86_64, PCRelativeNonTrailingDisplacementUsesDecodedInstructionEnd) {
  auto ImageOrErr = neverd::loadBinary(maskEqualBoundObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *FunctionSym =
      Image.findSymbol("jt_identity_pcrel_nontrailing");
  const neverd::Symbol *DataSym =
      Image.findSymbol("jt_identity_pcrel_nontrailing_data");
  ASSERT_NE(FunctionSym, nullptr);
  ASSERT_NE(DataSym, nullptr);

  auto FieldIt = std::find_if(
      Image.DataAddressRelocOperands.begin(),
      Image.DataAddressRelocOperands.end(), [&](const auto &Entry) {
        return Entry.first >= FunctionSym->Addr &&
               Entry.first < FunctionSym->Addr + FunctionSym->Size &&
               Entry.second.PCRelativeFromInstructionEnd;
      });
  ASSERT_NE(FieldIt, Image.DataAddressRelocOperands.end());
  const neverd::va_t FieldVA = FieldIt->first;
  EXPECT_EQ(FieldIt->second.TargetVA, neverd::InvalidVA);
  EXPECT_EQ(Image.RelocDataAddrs.count(DataSym->Addr), 0u);
  EXPECT_EQ(Image.WritableRelocDataAddrs.count(DataSym->Addr), 0u);
  EXPECT_EQ(Image.RelocDataAddrs.count(DataSym->Addr - 1), 0u);
  EXPECT_EQ(Image.WritableRelocDataAddrs.count(DataSym->Addr - 1), 0u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Function = Builder.build(
      Image, Decoder, FunctionSym->Addr, "jt_identity_pcrel_nontrailing");
  const auto Occurrence = std::find_if(
      Function.RelocatedInstructionAddressOccurrences.begin(),
      Function.RelocatedInstructionAddressOccurrences.end(),
      [&](const neverd::RelocatedInstructionAddressOccurrence &Item) {
        return Item.FieldVA == FieldVA;
      });
  ASSERT_NE(Occurrence, Function.RelocatedInstructionAddressOccurrences.end());
  EXPECT_EQ(Occurrence->TargetVA, DataSym->Addr);
  EXPECT_EQ(Occurrence->Provenance,
            neverd::ConstantAddressProvenance::DataAddress);

  bool SawExactDataAddress = false;
  for (const neverd::LowBlock &Block : Function.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        SawExactDataAddress |=
            Op.Inputs[I].isConst() && Op.Inputs[I].Offset == DataSym->Addr &&
            Op.Inputs[I].Provenance ==
                neverd::ConstantAddressProvenance::DataAddress;
  EXPECT_TRUE(SawExactDataAddress);

  // Corrupt the encoded displacement so the decoded target escapes the
  // relocation's authenticated owner.  Matching bits/field location alone
  // must not attach that owner's exact address provenance.
  const neverd::Section *DataOwner = Image.getSectionFor(DataSym->Addr);
  ASSERT_NE(DataOwner, nullptr);
  ASSERT_LE(FunctionSym->Addr + 7, neverd::InvalidVA);
  ASSERT_LE(DataOwner->VA + DataOwner->Size + 0x100, neverd::InvalidVA);
  const neverd::va_t EscapedTarget = DataOwner->VA + DataOwner->Size + 0x100;
  const int64_t EscapedDisp = static_cast<int64_t>(EscapedTarget) -
                              static_cast<int64_t>(FunctionSym->Addr + 7);
  const uint32_t EncodedEscapedDisp = static_cast<uint32_t>(EscapedDisp);
  ASSERT_TRUE(Image.writeVA(
      FieldVA, reinterpret_cast<const uint8_t *>(&EncodedEscapedDisp),
      sizeof(EncodedEscapedDisp)));
  FieldIt->second.EncodedValue = EncodedEscapedDisp;

  neverd::Decoder CorruptDecoder;
  ASSERT_TRUE(CorruptDecoder.init(neverd::Arch::X64));
  neverd::CFGBuilder CorruptBuilder;
  const neverd::LowFunc Corrupt =
      CorruptBuilder.build(Image, CorruptDecoder, FunctionSym->Addr,
                           "jt_identity_pcrel_nontrailing_corrupt");
  EXPECT_TRUE(Corrupt.RelocatedInstructionAddressOccurrences.empty());
  for (const neverd::LowBlock &Block : Corrupt.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        EXPECT_FALSE(Op.Inputs[I].isConst() &&
                     Op.Inputs[I].Offset == EscapedTarget &&
                     neverd::isExactAddressProvenance(Op.Inputs[I].Provenance));
}

TEST_F(JTE_X86_64, PublishedPCRelativeCodeOccurrenceRestoresCodeIdentity) {
  auto ImageOrErr = neverd::loadBinary(maskEqualBoundObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Caller =
      Image.findSymbol("jt_identity_pcrel_code_call");
  const neverd::Symbol *Target =
      Image.findSymbol("jt_identity_pcrel_code_target");
  ASSERT_NE(Caller, nullptr);
  ASSERT_NE(Target, nullptr);

  auto FieldIt = std::find_if(
      Image.CodeAddressRelocOperands.begin(),
      Image.CodeAddressRelocOperands.end(), [&](const auto &Entry) {
        return Entry.first >= Caller->Addr &&
               Entry.first < Caller->Addr + Caller->Size &&
               Entry.second.PCRelativeFromInstructionEnd;
      });
  ASSERT_NE(FieldIt, Image.CodeAddressRelocOperands.end());
  EXPECT_EQ(FieldIt->second.TargetVA, neverd::InvalidVA);
  EXPECT_EQ(Image.CodeRefTargets.count(Target->Addr), 0u)
      << "the loader must not publish a field-end approximation";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Function = Builder.build(Image, Decoder, Caller->Addr,
                                                 "jt_identity_pcrel_code_call");
  const auto Occurrence = std::find_if(
      Function.RelocatedInstructionAddressOccurrences.begin(),
      Function.RelocatedInstructionAddressOccurrences.end(),
      [&](const neverd::RelocatedInstructionAddressOccurrence &Item) {
        return Item.FieldVA == FieldIt->first;
      });
  ASSERT_NE(Occurrence, Function.RelocatedInstructionAddressOccurrences.end());
  EXPECT_EQ(Occurrence->TargetVA, Target->Addr);
  EXPECT_EQ(Occurrence->Provenance,
            neverd::ConstantAddressProvenance::CodeAddress);
  EXPECT_NE(std::find(Function.CodeRefTargets.begin(),
                      Function.CodeRefTargets.end(), Target->Addr),
            Function.CodeRefTargets.end());
}

TEST_F(JTE_X86_64, RuntimeSlotEscapePreservesRelocationMirror) {
  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string Body =
      llvmFunctionBody(LLVM.out, "jt_identity_runtime_slot_escape");
  ASSERT_FALSE(Body.empty()) << LLVM.out;
  const bool HasCase0 = Body.find("i64 0, label %") != std::string::npos ||
                        Body.find("i32 0, label %") != std::string::npos;
  const bool HasCase1 = Body.find("i64 1, label %") != std::string::npos ||
                        Body.find("i32 1, label %") != std::string::npos;
  EXPECT_TRUE(HasCase0) << Body;
  EXPECT_TRUE(HasCase1) << Body;
  const std::string Needle = "blockaddress(@jt_identity_runtime_slot_escape";
  size_t Count = 0;
  for (size_t Pos = LLVM.out.find(Needle); Pos != std::string::npos;
       Pos = LLVM.out.find(Needle, Pos + Needle.size()))
    ++Count;
  EXPECT_EQ(Count, 1u)
      << "a non-dispatch direct LOAD of runtime slot 0 must retain precisely "
         "that code-pointer relocation in the mirror:\n"
      << LLVM.out;
}

TEST_F(JTE_X86_64, TableBaseEscapePreservesWholeRelocationObject) {
  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string Body =
      llvmFunctionBody(LLVM.out, "jt_identity_table_base_escape");
  ASSERT_FALSE(Body.empty()) << LLVM.out;
  const bool HasCase0 = Body.find("i64 0, label %") != std::string::npos ||
                        Body.find("i32 0, label %") != std::string::npos;
  const bool HasCase1 = Body.find("i64 1, label %") != std::string::npos ||
                        Body.find("i32 1, label %") != std::string::npos;
  EXPECT_TRUE(HasCase0) << Body;
  EXPECT_TRUE(HasCase1) << Body;

  const std::string Needle = "blockaddress(@jt_identity_table_base_escape";
  size_t Count = 0;
  for (size_t Pos = LLVM.out.find(Needle); Pos != std::string::npos;
       Pos = LLVM.out.find(Needle, Pos + Needle.size()))
    ++Count;
  EXPECT_GE(Count, 2u) << "escaping the table base exposes every pointer slot, "
                          "not only slot 0:\n"
                       << LLVM.out;
}

TEST_F(JTE_X86_64, InteriorAddressEscapePreservesWholeRelocationObject) {
  auto Low = liftToLowIR(maskEqualBoundObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_identity_interior_address_escape");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("cst:0xED8:4"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("cst:0xEDA:4"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("cst:0xF3B:4"), std::string::npos) << LowBody;

  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string Body =
      llvmFunctionBody(LLVM.out, "jt_identity_interior_address_escape");
  ASSERT_FALSE(Body.empty()) << LLVM.out;
  const std::string Needle =
      "blockaddress(@jt_identity_interior_address_escape";
  size_t Count = 0;
  for (size_t Pos = LLVM.out.find(Needle); Pos != std::string::npos;
       Pos = LLVM.out.find(Needle, Pos + Needle.size()))
    ++Count;
  EXPECT_GE(Count, 3u)
      << "escaping an interior element pointer exposes the complete physical "
         "table object:\n"
      << LLVM.out;
}

TEST_F(JTE_X86_64, CrossFunctionConsumersVetoRelocationSuppression) {
  auto Low = liftToLowIR(maskEqualBoundObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "jt_identity_cross_function_sparse_dispatch");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("cst:0xF3C:4"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("cst:0xF3E:4"), std::string::npos) << LowBody;
  EXPECT_NE(LowBody.find("cst:0xF9F:4"), std::string::npos)
      << "a gap relocation independently read by another function must be "
         "restored as a CFG root in the table owner:\n"
      << LowBody;

  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string Needle =
      "blockaddress(@jt_identity_cross_function_sparse_dispatch";
  size_t Count = 0;
  for (size_t Pos = LLVM.out.find(Needle); Pos != std::string::npos;
       Pos = LLVM.out.find(Needle, Pos + Needle.size()))
    ++Count;
  EXPECT_GE(Count, 2u)
      << "cross-function direct LOADs of gap and runtime slots must veto the "
         "module-level suppression union:\n"
      << LLVM.out;
}

TEST_F(JTE_X86_64, CrossFunctionVetoReachesModuleFixedPoint) {
  auto Low = liftToLowIR(maskEqualBoundObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;

  const std::string FirstOwner =
      lowFunctionBody(Low.out, "jt_identity_cross_function_sparse_dispatch");
  ASSERT_FALSE(FirstOwner.empty()) << Low.out;
  EXPECT_NE(FirstOwner.find("cst:0xF9F:4"), std::string::npos)
      << "round one must restore the first table's gap root:\n"
      << FirstOwner;

  const std::string SecondOwner =
      lowFunctionBody(Low.out, "jt_identity_cross_function_chain_dispatch");
  ASSERT_FALSE(SecondOwner.empty()) << Low.out;
  EXPECT_NE(SecondOwner.find("cst:0xFA0:4"), std::string::npos) << SecondOwner;
  EXPECT_NE(SecondOwner.find("cst:0xFA2:4"), std::string::npos) << SecondOwner;
  EXPECT_NE(SecondOwner.find("cst:0x1003:4"), std::string::npos)
      << "the root restored in round one reads table2.slot1, so round two "
         "must restore table2's gap root:\n"
      << SecondOwner;
}

void JTE_X86_64::expectMutableTableFailsClosed(const fs::path &Object,
                                               const std::string &Function) {
  auto Low = liftToLowIR(Object);
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody = lowFunctionBody(Low.out, Function);
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("INDIR_BR"), std::string::npos)
      << "a mutable computed-goto remains an unresolved indirect branch, "
         "not a function-pointer call:\n"
      << LowBody;
  EXPECT_EQ(LowBody.find("INDIR_CALL"), std::string::npos) << LowBody;

  auto LLVM = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody = llvmFunctionBody(LLVM.out, Function);
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos)
      << "a writeable table mutation must not emit the stale static mapping:\n"
      << LLVMBody;
  EXPECT_NE(LLVMBody.find("llvm.trap"), std::string::npos)
      << "the unresolved mutable dispatch must fail closed loudly:\n"
      << LLVMBody;

  auto High = liftToHighIR(Object);
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody = lowFunctionBody(High.out, Function);
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(HighBody.find("switch"), std::string::npos)
      << "HighIR must not resurrect a stale switch (or selector const0):\n"
      << HighBody;
  EXPECT_NE(HighBody.find("goto"), std::string::npos)
      << "the unresolved mutable dispatch must stay explicit in HighIR:\n"
      << HighBody;
}

TEST_F(JTE_X86_64, CrossFunctionWritableTableStoreRejectsStaticSwitch) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_cross_dispatch");
}

TEST_F(JTE_X86_64, SameFunctionWritableTableStoreRejectsStaticSwitch) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_local_store");
}

TEST_F(JTE_X86_64, WritableTableEscapeToCallRejectsStaticSwitch) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_call_escape");
}

TEST_F(JTE_X86_64, WritableTableInsideEscapedFrameSlotRejectsStaticSwitch) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_frame_slot_escape");
}

TEST_F(JTE_X86_64, WritableTableStoredAfterFrameSlotEscapeRejectsStaticSwitch) {
  expectMutableTableFailsClosed(
      maskEqualBoundObj(), "jt_identity_writable_delayed_frame_slot_escape");
}

TEST_F(JTE_X86_64, WritableTableOutgoingStackArgumentRejectsStaticSwitch) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_stack_arg_escape");
}

TEST_F(JTE_X86_64,
       WritableTableSecondStackArgumentFrameEscapeRejectsStaticSwitch) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_stack_arg_frame_escape");
}

TEST_F(JTE_X86_64, WritableTablePrivateFrameSpillAcrossCallPreservesSwitch) {
  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_identity_writable_private_spill");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_NE(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 0)) << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 1)) << LLVMBody;
}

TEST_F(JTE_X86_64, StaleArgumentRegisterAliasDoesNotEscapeWritableTable) {
  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_identity_writable_arg_alias_clobber");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_NE(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 0)) << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 1)) << LLVMBody;
}

TEST_F(JTE_X86_64, LowByteSelfCopyPreservesWritableTableArgumentEscape) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_dil_self_escape");
}

TEST_F(JTE_X86_64, HighByteSelfCopyPreservesWritableTableArgumentEscape) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_dh_self_escape");
}

TEST_F(JTE_X86_64, NarrowStackPointerPivotEscapesWritableTable) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_esp_pivot_escape");
}

TEST_F(JTE_X86_64, NarrowStackPointerSelfTruncationEscapesWritableTable) {
  expectMutableTableFailsClosed(
      maskEqualBoundObj(), "jt_identity_writable_esp_self_truncate_escape");
}

TEST_F(JTE_X86_64, GlobalDataPointerToWritableTableRejectsStaticSwitch) {
  expectMutableTableFailsClosed(maskEqualBoundObj(),
                                "jt_identity_writable_indirect_dispatch");
}

TEST_F(JTE_X86_64, GlobalDataPointerToReadonlyTablePreservesSwitch) {
  auto LLVM = liftToLLVMIRUnopt(maskEqualBoundObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "jt_identity_readonly_dataptr_dispatch");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_NE(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 0)) << LLVMBody;
  EXPECT_TRUE(llvmHasSwitchCase(LLVMBody, 1)) << LLVMBody;

  auto High = liftToHighIR(maskEqualBoundObj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "jt_identity_readonly_dataptr_dispatch");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_NE(HighBody.find("switch"), std::string::npos) << HighBody;
}

TEST_F(JTE_X86_64, ReadOnlyTableKeepsItsSwitchBesideAStoreThatWouldFault) {
  // The writer walks a pointer over the read-only table; a store that reaches
  // it faults, so it cannot change a slot the switch later reads.  The same
  // writer over a writable table makes that switch unsafe (below).
  auto ImageOrErr = neverd::loadBinary(moduleReadOnlyTableWriterObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  DirectPipelineRun Run = runPipelineWithEvidenceBudget(*ImageOrErr, 256);
  ASSERT_TRUE(Run.Result.Success) << Run.Result.Error;
  const std::string Body =
      llvmFunctionBody(Run.LLVMIR, "module_ro_owner_dispatch");
  ASSERT_FALSE(Body.empty()) << Run.LLVMIR;
  EXPECT_NE(Body.find("switch i"), std::string::npos) << Body;
  for (int Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << Body;
}

TEST_F(JTE_X86_64, UnrelatedAddressInductionDoesNotPoisonModuleOwners) {
  auto ImageOrErr = neverd::loadBinary(moduleAddressOwnerInductionObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Safe = Image.findSymbol("module_owner_safe_dispatch");
  const neverd::Symbol *Mutated =
      Image.findSymbol("module_owner_mutated_dispatch");
  const neverd::Symbol *Writer =
      Image.findSymbol("module_owner_mutated_loop_writer");
  const neverd::Symbol *Unrelated =
      Image.findSymbol("module_owner_unrelated_pointer_induction");
  ASSERT_NE(Safe, nullptr);
  ASSERT_NE(Mutated, nullptr);
  ASSERT_NE(Writer, nullptr);
  ASSERT_NE(Unrelated, nullptr);

  std::set<neverd::va_t> Entries{Safe->Addr, Mutated->Addr, Writer->Addr,
                                 Unrelated->Addr};
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  const neverd::LowFunc SafeCandidate =
      Builder.build(Image, Decoder, Safe->Addr, Safe->Name);
  const neverd::LowFunc MutatedCandidate =
      Builder.build(Image, Decoder, Mutated->Addr, Mutated->Name);
  ASSERT_EQ(SafeCandidate.JumpTables.size(), 1u);
  ASSERT_EQ(SafeCandidate.JumpTables.front().Targets.size(), 2u);
  ASSERT_FALSE(SafeCandidate.JumpTables.front().StorageRanges.empty());
  ASSERT_EQ(MutatedCandidate.JumpTables.size(), 1u);
  ASSERT_EQ(MutatedCandidate.JumpTables.front().Targets.size(), 20u);
  ASSERT_FALSE(MutatedCandidate.JumpTables.front().StorageRanges.empty());

  DirectPipelineRun Run = runPipelineWithEvidenceBudget(Image, 256);
  ASSERT_TRUE(Run.Result.Success) << Run.Result.Error;

  const std::string SafeBody =
      llvmFunctionBody(Run.LLVMIR, "module_owner_safe_dispatch");
  ASSERT_FALSE(SafeBody.empty()) << Run.LLVMIR;
  EXPECT_NE(SafeBody.find("switch i"), std::string::npos) << SafeBody;
  EXPECT_TRUE(llvmHasSwitchCase(SafeBody, 0)) << SafeBody;
  EXPECT_TRUE(llvmHasSwitchCase(SafeBody, 1)) << SafeBody;

  const std::string MutatedBody =
      llvmFunctionBody(Run.LLVMIR, "module_owner_mutated_dispatch");
  ASSERT_FALSE(MutatedBody.empty()) << Run.LLVMIR;
  EXPECT_EQ(MutatedBody.find("switch i"), std::string::npos) << MutatedBody;
  EXPECT_NE(MutatedBody.find("llvm.trap"), std::string::npos) << MutatedBody;
}

TEST_F(JTE_X86_64, WidenedTableRootAliasesOverlappingLogicalSubtable) {
  auto ImageOrErr = neverd::loadBinary(moduleAddressOwnerInductionObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const auto Data =
      std::find_if(Image.Sections.begin(), Image.Sections.end(),
                   [](const neverd::Section &S) {
                     return S.Name == ".data.module_address_owner_induction";
                   });
  ASSERT_NE(Data, Image.Sections.end());

  const neverd::JumpTableStorageRange Safe{Data->VA, 8, 8, 2};
  const neverd::JumpTableStorageRange Wide{Data->VA + 24, 8, 8, 20};
  const neverd::JumpTableStorageRange Nested{Wide.BaseAddr + 18 * 8, 8, 8, 2};
  const neverd::JumpTableStorageRange Strided{Wide.BaseAddr, 4, 8, 20};
  const neverd::JumpTableStorageRange Padding{Wide.BaseAddr + 4, 4, 8, 20};
  EXPECT_TRUE(neverd::pipeline_detail::tableObjectSummaryMayAlias(
      Image, Wide.BaseAddr, Wide, Nested.BaseAddr, Nested));
  EXPECT_FALSE(neverd::pipeline_detail::tableObjectSummaryMayAlias(
      Image, Wide.BaseAddr, Wide, Safe.BaseAddr, Safe));
  EXPECT_FALSE(neverd::pipeline_detail::tableObjectSummaryMayAlias(
      Image, Strided.BaseAddr, Strided, Padding.BaseAddr, Padding));

  neverd::BinaryImage AdjacentImage;
  neverd::Section LeftSection;
  LeftSection.Name = "left";
  LeftSection.VA = 0x1000;
  LeftSection.Size = 0x10;
  LeftSection.Flags = neverd::SegmentFlags::Readable;
  neverd::Section RightSection;
  RightSection.Name = "right";
  RightSection.VA = 0x1010;
  RightSection.Size = 0x10;
  RightSection.Flags = neverd::SegmentFlags::Readable;
  AdjacentImage.Sections = {LeftSection, RightSection};
  neverd::Segment MappedSegment;
  MappedSegment.Name = "mapped";
  MappedSegment.VA = 0x1000;
  MappedSegment.Size = 0x20;
  MappedSegment.Flags = neverd::SegmentFlags::Readable;
  AdjacentImage.Segments.push_back(std::move(MappedSegment));
  const neverd::JumpTableStorageRange CrossesBoundary{0x1008, 8, 8, 2};
  const neverd::JumpTableStorageRange InRightSection{0x1010, 8, 8, 1};
  EXPECT_TRUE(neverd::pipeline_detail::tableObjectSummaryMayAlias(
      AdjacentImage, CrossesBoundary.BaseAddr, CrossesBoundary,
      InRightSection.BaseAddr, InRightSection));

  std::vector<neverd::JumpTableStorageRange> ManyLeft;
  std::vector<neverd::JumpTableStorageRange> ManyRight;
  for (uint64_t I = 0; I < 65; ++I) {
    ManyLeft.push_back({0x2000 + I * 16, 8, 8, 1});
    ManyRight.push_back({0x200000 + I * 16, 8, 8, 1});
  }
  EXPECT_TRUE(neverd::pipeline_detail::tableObjectSummaryMayAlias(
      AdjacentImage, ManyLeft.front().BaseAddr, ManyLeft,
      ManyRight.front().BaseAddr, ManyRight));
}

TEST_F(JTE_X86_64, ModuleArbitrationPropagatesWidenedRootToOverlappingOwner) {
  auto ImageOrErr = neverd::loadBinary(moduleAddressOwnerInductionObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Safe = Image.findSymbol("module_owner_safe_dispatch");
  const neverd::Symbol *Mutated =
      Image.findSymbol("module_owner_mutated_dispatch");
  const neverd::Symbol *Writer =
      Image.findSymbol("module_owner_mutated_loop_writer");
  const neverd::Symbol *Unrelated =
      Image.findSymbol("module_owner_unrelated_pointer_induction");
  ASSERT_NE(Safe, nullptr);
  ASSERT_NE(Mutated, nullptr);
  ASSERT_NE(Writer, nullptr);
  ASSERT_NE(Unrelated, nullptr);

  std::set<neverd::va_t> Entries{Safe->Addr, Mutated->Addr, Writer->Addr,
                                 Unrelated->Addr};
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::X64));
  neverd::CFGBuilder Builder;
  Builder.setKnownFuncEntries(&Entries);
  neverd::LowFunc SafeCandidate =
      Builder.build(Image, Decoder, Safe->Addr, Safe->Name);
  neverd::LowFunc MutatedCandidate =
      Builder.build(Image, Decoder, Mutated->Addr, Mutated->Name);
  neverd::LowFunc WriterCandidate =
      Builder.build(Image, Decoder, Writer->Addr, Writer->Name);
  ASSERT_EQ(SafeCandidate.JumpTables.size(), 1u);
  ASSERT_EQ(MutatedCandidate.JumpTables.size(), 1u);
  const neverd::JumpTable &WideTable = MutatedCandidate.JumpTables.front();
  const neverd::va_t WideBranch = WideTable.InsnAddr;
  ASSERT_GE(WideTable.StorageRanges.size(), 20u);
  std::vector<neverd::JumpTableStorageRange> NestedRanges(
      WideTable.StorageRanges.end() - 2, WideTable.StorageRanges.end());
  constexpr neverd::va_t NestedBranch = 0x7FFF0000;
  neverd::JumpTable NestedTable;
  NestedTable.InsnAddr = NestedBranch;
  NestedTable.BaseAddr = NestedRanges.front().BaseAddr;
  NestedTable.HasBaseAddr = true;
  NestedTable.EntrySize = NestedRanges.front().EntrySize;
  NestedTable.EntryStride = NestedRanges.front().EntryStride;
  NestedTable.StorageRanges = std::move(NestedRanges);
  neverd::LowFunc NestedOwner;
  NestedOwner.Entry = NestedBranch;
  NestedOwner.Name = "synthetic_overlapping_subtable_owner";
  NestedOwner.JumpTables.push_back(std::move(NestedTable));

  std::vector<neverd::LowFunc> Functions;
  Functions.push_back(std::move(SafeCandidate));
  Functions.push_back(std::move(MutatedCandidate));
  Functions.push_back(std::move(WriterCandidate));
  Functions.push_back(std::move(NestedOwner));
  const neverd::pipeline_detail::ModuleJumpTableArbitrationTestResult Result =
      neverd::pipeline_detail::arbitrateModuleJumpTablesForTesting(Image,
                                                                   Functions);
  ASSERT_TRUE(Result.AnalysisComplete);
  EXPECT_EQ(Result.UnsafeBranches.count(WideBranch), 1u);
  EXPECT_EQ(Result.UnsafeBranches.count(NestedBranch), 1u);
  EXPECT_EQ(Result.UnsafeBranches.count(
                Functions.front().JumpTables.front().InsnAddr),
            0u);
}

TEST_F(JTE_X86_64, EvidenceBudgetDoesNotCaptureIndexedCallbackTailCall) {
  auto ImageOrErr = neverd::loadBinary(maskEqualBoundObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::Symbol *Table =
      ImageOrErr->findSymbol("jt_identity_callback_tailcall_table");
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 2u * 8u);
  DirectPipelineRun Run = runPipelineWithEvidenceBudget(*ImageOrErr, 0);
  ASSERT_TRUE(Run.Result.Success) << Run.Result.Error;
  const neverd::LowFunc *Low =
      findLowFunction(Run.Result, "jt_identity_callback_tailcall");
  ASSERT_NE(Low, nullptr);
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::RETURN));
  EXPECT_FALSE(lowFunctionHasOpcode(*Low, neverd::NdOp::INDIR_BR));

  const std::string LLVMBody =
      llvmFunctionBody(Run.LLVMIR, "jt_identity_callback_tailcall");
  ASSERT_FALSE(LLVMBody.empty()) << Run.LLVMIR;
  EXPECT_NE(LLVMBody.find("call"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("ret"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("llvm.trap"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
}

TEST_F(JTE_X86_64, IncompleteMaskDomainDoesNotCaptureIndexedCallbackTailCall) {
  auto ImageOrErr = neverd::loadBinary(maskEqualBoundObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_incomplete_mask_callback_table");
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 2u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            2);

  DirectPipelineRun Run = runPipelineWithEvidenceBudget(Image, 0);
  ASSERT_TRUE(Run.Result.Success) << Run.Result.Error;
  const neverd::LowFunc *Low = findLowFunction(
      Run.Result, "jt_identity_incomplete_mask_callback_tailcall");
  ASSERT_NE(Low, nullptr);
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::INT_AND));
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::RETURN));
  EXPECT_FALSE(lowFunctionHasOpcode(*Low, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Low->JumpTables.empty());
  EXPECT_TRUE(Low->UnsafeIndirectBranchAddresses.empty());

  const std::string LLVMBody = llvmFunctionBody(
      Run.LLVMIR, "jt_identity_incomplete_mask_callback_tailcall");
  ASSERT_FALSE(LLVMBody.empty()) << Run.LLVMIR;
  EXPECT_NE(LLVMBody.find("call"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("ret"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("llvm.trap"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
}

TEST_F(JTE_X86_64, IncompleteMaskDomainValidatesWholeSizedCallbackObject) {
  auto ImageOrErr = neverd::loadBinary(maskEqualBoundObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_incomplete_mask_prefix_callback_tailcall");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_incomplete_mask_prefix_callback_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 4u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            4);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_AND));
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64,
       IncompleteMaskDomainRejectsNestedFunctionSymbolsWithoutEntrySet) {
  auto ImageOrErr = neverd::loadBinary(maskEqualBoundObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_incomplete_mask_nested_function_tailcall");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_incomplete_mask_nested_function_table");
  const neverd::Symbol *CallbackA =
      Image.findSymbol("jt_identity_nested_callback_a");
  const neverd::Symbol *CallbackB =
      Image.findSymbol("jt_identity_nested_callback_b");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_NE(CallbackA, nullptr);
  ASSERT_NE(CallbackB, nullptr);
  ASSERT_EQ(Table->Size, 2u * 8u);
  ASSERT_TRUE(Image.hasFunctionSymbolAt(CallbackA->Addr));
  ASSERT_TRUE(Image.hasFunctionSymbolAt(CallbackB->Addr));

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_AND));
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::RETURN));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, EvidenceBudgetDoesNotClaimNextEntryOnlyCallbackEnvelope) {
  auto ImageOrErr = neverd::loadBinary(maskEqualBoundObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  DirectPipelineRun Run = runPipelineWithEvidenceBudget(*ImageOrErr, 0);
  ASSERT_TRUE(Run.Result.Success) << Run.Result.Error;
  const neverd::LowFunc *Low = findLowFunction(
      Run.Result, "jt_identity_unsized_local_callback_tailcall");
  ASSERT_NE(Low, nullptr);
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::RETURN));
  EXPECT_FALSE(lowFunctionHasOpcode(*Low, neverd::NdOp::INDIR_BR));

  const std::string LLVMBody = llvmFunctionBody(
      Run.LLVMIR, "jt_identity_unsized_local_callback_tailcall");
  ASSERT_FALSE(LLVMBody.empty()) << Run.LLVMIR;
  EXPECT_NE(LLVMBody.find("call"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("ret"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("llvm.trap"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
}

TEST_F(JTE_X86_64, EvidenceBudgetDoesNotClaimUnsizedSelfCallbackTable) {
  auto ImageOrErr = neverd::loadBinary(maskEqualBoundObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  DirectPipelineRun Run = runPipelineWithEvidenceBudget(*ImageOrErr, 0);
  ASSERT_TRUE(Run.Result.Success) << Run.Result.Error;
  const neverd::LowFunc *Low =
      findLowFunction(Run.Result, "jt_identity_unsized_self_callback_tailcall");
  ASSERT_NE(Low, nullptr);
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(*Low, neverd::NdOp::RETURN));
  EXPECT_FALSE(lowFunctionHasOpcode(*Low, neverd::NdOp::INDIR_BR));

  const std::string LLVMBody = llvmFunctionBody(
      Run.LLVMIR, "jt_identity_unsized_self_callback_tailcall");
  ASSERT_FALSE(LLVMBody.empty()) << Run.LLVMIR;
  EXPECT_NE(LLVMBody.find("call"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("ret"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("llvm.trap"), std::string::npos) << LLVMBody;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
}

TEST_F(JTE_X86_64, PatchObjSkips) {
  auto R = patchBinary(jteX64Obj());
  EXPECT_NE(R.exitCode, 0) << "ELF .o should not be directly patchable";
}

//===----------------------------------------------------------------------===//
// Two-level (index-byte) table — the MSVC-style `jmptab[idxtab[switchvar]]`
// sparse-switch lowering.  Recovery must dispatch on the real switch variable
// (one case per value) rather than on the intermediate address-table index.
//===----------------------------------------------------------------------===//

static fs::path twoLevelObj() {
  return fs::path(TEST_OBJ_DIR) / "test_twolevel_switch.o";
}

TEST_F(JTE_X86_64, TwoLevelAllStagesSucceed) { verifyAllStages(twoLevelObj()); }

TEST_F(JTE_X86_64, TwoLevelDispatchesOnRealVariable) {
  // Inspect recovery before LLVM may replace a constant-result switch with
  // an equivalent lookup table using the target's data layout.
  auto R = liftToLLVMIRUnopt(twoLevelObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  // A pointer-width extension may remain before optimization. Follow its
  // definition to the original argument and reject an index-table load.
  const auto Body = llvmFunctionBody(R.out, "twolevel_abs");
  const auto Selector = llvmSwitchConditionToken(Body);
  ASSERT_TRUE(Selector) << Body;
  EXPECT_TRUE(llvmSSAValueDependsOn(Body, *Selector, "%arg0")) << Body;
  EXPECT_FALSE(llvmSSAValueDependencyContains(Body, *Selector, "load", ""))
      << Body;
}

TEST_F(JTE_X86_64, TwoLevelRecoversAllCases) {
  auto R = liftToLLVMIRUnopt(twoLevelObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  // All original selector values, rather than only five address-table slots.
  const auto Body = llvmFunctionBody(R.out, "twolevel_abs");
  for (unsigned I = 0; I != 21; ++I)
    EXPECT_TRUE(llvmHasSwitchCase(Body, I)) << I << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 21)) << Body;
}

TEST_F(JTE_X86_64, TwoLevelNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(twoLevelObj());
}

//===----------------------------------------------------------------------===//
// Unguarded, mask-bounded ABSOLUTE tables — `switch(x & mask)` lowered non-PIC
// to `jmp *table(,index,8)` with absolute code-pointer entries and no `cmp`
// range guard.  The table must be bounded by its code-pointer relocation run
// (its exact physical entry count); a resolver that only trusts a comparison
// guard drops every target and miscompiles the dispatch into dead control flow.
//===----------------------------------------------------------------------===//

static fs::path maskedAbsObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_masked_abs.o";
}

TEST_F(JTE_X86_64, MaskedAbsAllStagesSucceed) {
  verifyAllStages(maskedAbsObj());
}

TEST_F(JTE_X86_64, MaskedAbsContiguousRecoversSwitch) {
  auto R = liftToLLVMIR(maskedAbsObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  // The mask-bounded absolute switch must recover as a real dispatch, not a
  // dead table load with the indirect branch dropped.  The dispatch is on the
  // masked index (an iN value, N = mask width), so accept any switch width.
  EXPECT_TRUE(R.contains("switch i") || R.contains("indirectbr"))
      << "Expected a recovered switch/indirectbr for the mask-bounded absolute "
         "table:\n"
      << R.out;
}

TEST_F(JTE_X86_64, MaskedAbsRecoversManyCases) {
  auto R = liftToLLVMIR(maskedAbsObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  // Both functions have 16 distinct in-range arms.  Count switch arm edges
  // (", label %") across both recovered switches; recovering both tables yields
  // well over 24, while dropping either collapses far below it.
  size_t Arms = 0;
  for (std::string::size_type P = R.out.find(", label %", 0);
       P != std::string::npos; P = R.out.find(", label %", P + 1))
    ++Arms;
  EXPECT_GE(Arms, 24u)
      << "Expected many recovered case arms across the two mask-bounded "
         "tables, got "
      << Arms << ":\n"
      << R.out;
}

TEST_F(JTE_X86_64, MaskedAbsNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(maskedAbsObj());
}

//===----------------------------------------------------------------------===//
// World-class adversarial shapes — a merged (PHI) switch variable, a genuine
// distinct default block, a signed switch with negative base and interior gap,
// and a nested switch sharing index dataflow.  These stress switch-variable
// identification across merged paths, default-edge preservation, and exact
// (signed) case-label recovery — the axes a path-intersection recovery model
// must get right.
//===----------------------------------------------------------------------===//

static fs::path worldClassObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_worldclass.o";
}

TEST_F(JTE_X86_64, WorldClassAllStagesSucceed) {
  verifyAllStages(worldClassObj());
}

TEST_F(JTE_X86_64, WorldClassNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(worldClassObj());
}

TEST_F(JTE_X86_64, WorldClassNoConstantTrueBranches) {
  verifyNoConstantTrueBranch(worldClassObj());
}

// The merged switch variable (k = phi(a+1, b+2)) must still recover a real
// multi-way dispatch: the recovered switch condition is the value common to
// both incoming paths, so a switch with many arms survives.
TEST_F(JTE_X86_64, WorldClassMergedVariableRecoversSwitch) {
  auto R = liftToLLVMIR(worldClassObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  size_t Arms = 0;
  for (std::string::size_type P = R.out.find(", label %", 0);
       P != std::string::npos; P = R.out.find(", label %", P + 1))
    ++Arms;
  EXPECT_TRUE(R.contains("switch i"))
      << "Expected a recovered switch across the adversarial tables:\n"
      << R.out;
  EXPECT_GE(Arms, 20u)
      << "Expected many recovered case arms across the four switches, got "
      << Arms << ":\n"
      << R.out;
}

// A genuinely guarded switch has a distinct default block (SINK = y*3 + 1); its
// out-of-range computation must be preserved rather than folded onto a case.
// The `y * 3` multiply is the unique default signature in the module (case
// bodies multiply by other constants), so its survival proves the out-of-range
// edge was kept as a distinct destination and the recovered switch dispatches
// on the source variable (not the table index).
TEST_F(JTE_X86_64, WorldClassDefaultBlockPreserved) {
  auto R = liftToLLVMIR(worldClassObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(R.contains("switch i32 %arg0"))
      << "Expected wc_guard_default to dispatch on the source variable:\n"
      << R.out;
  // Find a `mul i32 <x>, 3` line (clang may keep the multiply or
  // strength-reduce it; the resolver run here keeps the multiply), proving the
  // default's y*3 computation survived as a live, distinct block.
  bool FoundMul3 = false;
  for (std::string::size_type P = R.out.find("mul i32 ", 0);
       P != std::string::npos; P = R.out.find("mul i32 ", P + 1)) {
    std::string::size_type Eol = R.out.find('\n', P);
    std::string Line = R.out.substr(P, Eol - P);
    if (Line.size() >= 3 && Line.compare(Line.size() - 3, 3, ", 3") == 0) {
      FoundMul3 = true;
      break;
    }
  }
  EXPECT_TRUE(FoundMul3)
      << "Expected the distinct default computation (y * 3) to survive:\n"
      << R.out;
}

// The signed switch with a negative base must present the true negative labels
// rather than a 0-based normalized index.
TEST_F(JTE_X86_64, WorldClassSignedNegativeLabels) {
  auto R = decompileToHighC(worldClassObj());
  ASSERT_EQ(R.exitCode, 0) << "Decompile failed: " << R.err;
  std::ifstream IFS(tmpFile("decompiled_high.c"));
  ASSERT_TRUE(IFS) << "C output file not created";
  std::ostringstream SS;
  SS << IFS.rdbuf();
  std::string C = SS.str();
  EXPECT_NE(C.find("case -4:"), std::string::npos)
      << "Expected negative case label -4 from wc_signed_gap:\n"
      << C;
  EXPECT_NE(C.find("case -3:"), std::string::npos)
      << "Expected negative case label -3 from wc_signed_gap:\n"
      << C;
}

//===----------------------------------------------------------------------===//
// Computed-goto (threaded dispatch) — `goto *tab[idx]` with a function-local
// code-pointer label table, compiled at -O0 so the table load is decoupled
// from the indirect branch by a spill/reload relay.  A single dispatch site and
// a many-goto-site shared dispatch both recover a real multi-way switch rather
// than degrading to an indirect tail call.
//===----------------------------------------------------------------------===//

static fs::path cgotoObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_cgoto.o";
}

static fs::path stackMemcpyObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_stack_memcpy.o";
}

static neverd::LowFunc buildNamedLowFunction(neverd::BinaryImage &Image,
                                             llvm::StringRef Name) {
  const neverd::Symbol *Function = Image.findSymbol(Name.str());
  EXPECT_NE(Function, nullptr);
  if (!Function)
    return {};
  neverd::Decoder Decoder;
  EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  return Builder.build(Image, Decoder, Function->Addr, Function->Name);
}

TEST_F(JTE_X86_64, StackMemcpyLengthClobberFailsClosed) {
  auto ImageOrErr = neverd::loadBinary(stackMemcpyObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::LowFunc Low =
      buildNamedLowFunction(*ImageOrErr, "jt_stack_memcpy_length_clobber");

  bool Saw56 = false;
  bool Saw64 = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Opcode == neverd::NdOp::COPY && Op.NumInputs == 1 &&
          Op.Output.Size == 4 && Op.Inputs[0].isConst()) {
        Saw56 |= Op.Inputs[0].Offset == 56;
        Saw64 |= Op.Inputs[0].Offset == 64;
      }
  ASSERT_TRUE(Saw56 && Saw64)
      << "fixture must keep both feasible CALL-time length definitions";
  EXPECT_TRUE(Low.JumpTables.empty());
}

TEST_F(JTE_X86_64, RegisterABIMemcpyRejectsCdeclStackDecoys) {
  auto ImageOrErr = neverd::loadBinary(stackMemcpyObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::LowFunc Low = buildNamedLowFunction(
      *ImageOrErr, "jt_stack_memcpy_register_abi_cdecl_decoys");

  EXPECT_TRUE(Low.JumpTables.empty())
      << "cdecl-shaped decoys must not promote the jump to a local-table "
         "candidate";
  // The copied table holds this function's own labels and the frame is live
  // at the jump, so it is no tail call: the labels its value can name are
  // dispatched by value.
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_EQ(Low.ValueDispatches.size(), 1u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, ComputedGotoAllStagesSucceed) {
  verifyAllStages(cgotoObj());
}

TEST_F(JTE_X86_64, ComputedGotoNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(cgotoObj());
}

// Neither computed-goto dispatch may survive as an indirect branch or degrade
// to an indirect tail call; both must recover as real multi-way switches.
TEST_F(JTE_X86_64, ComputedGotoRecoversDispatch) {
  auto R = liftToLLVMIR(cgotoObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_FALSE(R.contains("indirectbr"))
      << "Computed-goto dispatch left an unresolved indirect branch:\n"
      << R.out;
  size_t Switches = 0;
  for (std::string::size_type P = R.out.find("switch i", 0);
       P != std::string::npos; P = R.out.find("switch i", P + 1))
    ++Switches;
  EXPECT_GE(Switches, 2u)
      << "Expected both computed-goto sites to recover as switches:\n"
      << R.out;
  // The single-site dispatch (cg_single) must not degrade into an indirect
  // call of a loaded pointer (the tail-call fallback for an unresolved table).
  bool CgSingleHasIndirectCall = false;
  std::string::size_type F = R.out.find("@cg_single");
  if (F != std::string::npos) {
    std::string::size_type End = R.out.find("\n}", F);
    std::string Body = R.out.substr(F, End - F);
    CgSingleHasIndirectCall = Body.find("call i64 %") != std::string::npos ||
                              Body.find("call i32 %") != std::string::npos;
  }
  EXPECT_FALSE(CgSingleHasIndirectCall)
      << "cg_single degraded to an indirect tail call:\n"
      << R.out;
}

TEST_F(JTE_X86_64, StackTableEvidenceBudgetExhaustionIsTransactionalAndOpaque) {
  auto ImageOrErr = neverd::loadBinary(cgotoObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("cg_local_budget");
  ASSERT_NE(Function, nullptr);

  auto BuildWithBudget = [&](size_t Budget) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::X64));
    neverd::CFGBuilder Builder;
    Builder.setStackTableEvidenceBudgetForTesting(Budget);
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  };
  auto Recovered = [](const neverd::LowFunc &Low) {
    return !Low.JumpTables.empty();
  };

  const neverd::LowFunc Full =
      BuildWithBudget(neverd::limits::kMaxJumpTableStackEvidenceWork);
  ASSERT_TRUE(Recovered(Full));
  ASSERT_EQ(Full.JumpTables.size(), 1u);
  const neverd::va_t Branch = Full.JumpTables.front().InsnAddr;

  size_t Lo = 1;
  size_t Hi = neverd::limits::kMaxJumpTableStackEvidenceWork;
  while (Lo < Hi) {
    const size_t Mid = Lo + (Hi - Lo) / 2;
    if (Recovered(BuildWithBudget(Mid)))
      Hi = Mid;
    else
      Lo = Mid + 1;
  }
  const size_t MinimumSuccessfulBudget = Lo;
  ASSERT_GT(MinimumSuccessfulBudget, 0u);
  EXPECT_TRUE(Recovered(BuildWithBudget(MinimumSuccessfulBudget)));

  const neverd::LowFunc Exhausted =
      BuildWithBudget(MinimumSuccessfulBudget - 1);
  EXPECT_TRUE(Exhausted.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Exhausted, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Exhausted.UnsafeIndirectBranchAddresses.count(Branch));
}

TEST_F(JTE_X86_64, PatchELFExecutable) {
  auto ElfExe = fs::path(TEST_OBJ_DIR) / "test_jumptable_enhanced_elf";
  if (!fs::exists(ElfExe))
    GTEST_SKIP() << "ELF executable not built (ld.lld not available)";
  auto R = patchBinary(ElfExe);
  ASSERT_EQ(R.exitCode, 0) << "ELF patch failed: " << R.err;
  auto PatchedFile = tmpFile("patched");
  EXPECT_TRUE(fs::exists(PatchedFile)) << "Patched binary not created";
  if (fs::exists(PatchedFile))
    EXPECT_GT(fs::file_size(PatchedFile), 0u) << "Patched binary is empty";
}

//===----------------------------------------------------------------------===//
// AArch64
//===----------------------------------------------------------------------===//

class JTE_AArch64 : public NeverDLiftTest {};

static fs::path jteA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_enhanced_a64.o";
}

static fs::path indexIdentityA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_index_identity_a64.o";
}

static fs::path gccCompactA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_gcc_compact_a64.o";
}

static fs::path gccInflateA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_inflate_gcc_a64.o";
}

static fs::path maskedLaneA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_masked_lane_a64.o";
}

static fs::path fullLaneZextA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_full_lane_zext_a64.o";
}

static fs::path savedBaseA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_saved_base_a64.o";
}

static fs::path byteLoopA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_byte_loop_a64.o";
}

static fs::path pageoffWrongBaseA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_pageoff_wrong_base_a64.o";
}

static fs::path pageoffReachingA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_pageoff_reaching_a64.o";
}

static fs::path pageoffAlternativesA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_pageoff_alternatives_a64.o";
}

static fs::path pageoffNominalMissA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_pageoff_nominal_miss_a64.o";
}

static neverd::BinaryImage
a64StrictSourceSpanImage(bool RightWritable = false) {
  neverd::BinaryImage Image;
  Image.Arch = neverd::Arch::AArch64;
  Image.Format = neverd::BinaryFormat::ELF;
  Image.Bits = neverd::Bitness::Bits64;
  Image.IsRelocatable = false;

  neverd::Segment Mapped;
  Mapped.Name = "rodata";
  Mapped.VA = 0x1000;
  Mapped.Size = RightWritable ? 0x10 : 0x20;
  Mapped.FileSz = Mapped.Size;
  Mapped.Flags = neverd::SegmentFlags::Readable;
  Mapped.Data.resize(Mapped.Size);
  Image.Segments.push_back(std::move(Mapped));
  if (RightWritable) {
    // Runtime permissions belong to mappings, not finer section metadata.
    neverd::Segment Writable = Image.Segments.front();
    Writable.VA = 0x1010;
    Writable.Flags = Writable.Flags | neverd::SegmentFlags::Writable;
    Image.Segments.push_back(std::move(Writable));
  }

  neverd::Section Left;
  Left.Name = ".rodata.left";
  Left.VA = 0x1000;
  Left.Size = 0x10;
  Left.FileSz = 0x10;
  Left.Flags = neverd::SegmentFlags::Readable;
  Image.Sections.push_back(std::move(Left));

  neverd::Section Right;
  Right.Name = ".rodata.right";
  Right.VA = 0x1010;
  Right.Size = 0x10;
  Right.FileSz = 0x10;
  Right.Flags = neverd::SegmentFlags::Readable;
  if (RightWritable)
    Right.Flags = Right.Flags | neverd::SegmentFlags::Writable;
  Image.Sections.push_back(std::move(Right));
  return Image;
}

TEST_F(JTE_AArch64, RelocationFreeLoadCannotCrossSourceOwner) {
  const neverd::BinaryImage Image = a64StrictSourceSpanImage();
  ASSERT_EQ(neverd::exactImmutableDataSpanOwner(Image, 0x1008, 8, 0x1000),
            std::optional<neverd::va_t>{0x1000});
  EXPECT_FALSE(neverd::exactImmutableDataSpanOwner(Image, 0x100c, 8, 0x1000))
      << "an authenticated ADRP/ADD address does not authorize LOAD bytes "
         "owned by the adjacent object";
}

TEST_F(JTE_AArch64, RelocationFreeLoadCannotDereferenceOwnerOnePast) {
  const neverd::BinaryImage Image = a64StrictSourceSpanImage();
  ASSERT_EQ(neverd::exactImmutableDataSpanOwner(Image, 0x1010, 8, 0x1010),
            std::optional<neverd::va_t>{0x1010});
  EXPECT_FALSE(neverd::exactImmutableDataSpanOwner(Image, 0x1010, 8, 0x1000))
      << "the left object's legal one-past pointer is not authority to read "
         "the adjacent right object";
}

TEST_F(JTE_AArch64, RelocationFreeMemcpyRejectsRuntimeWritableSourceSpan) {
  const neverd::BinaryImage Image = a64StrictSourceSpanImage(true);
  ASSERT_EQ(neverd::exactImmutableDataSpanOwner(Image, 0x1000, 0x10, 0x1000),
            std::optional<neverd::va_t>{0x1000});
  EXPECT_FALSE(neverd::exactImmutableDataSpanOwner(Image, 0x1010, 0x10, 0x1010))
      << "the exact memcpy length must remain inside immutable source bytes";
}

static fs::path widthMismatchA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_width_mismatch_a64.o";
}

TEST_F(JTE_AArch64, AllStagesSucceed) { verifyAllStages(jteA64Obj()); }

TEST_F(JTE_AArch64, LowIRHasBranchOrIndirect) {
  auto R = liftToLowIR(jteA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(R.contains("INDIR_BR") || R.contains("COND_BR"))
      << "Expected INDIR_BR or COND_BR in AArch64 LowIR";
}

TEST_F(JTE_AArch64, HighIRHasControlFlow) {
  auto R = liftToHighIR(jteA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  bool HasControl = R.out.find("switch") != std::string::npos ||
                    R.out.find("case ") != std::string::npos ||
                    R.out.find("if") != std::string::npos ||
                    R.out.find("return") != std::string::npos;
  EXPECT_TRUE(HasControl) << "Expected control flow in HighIR";
}

TEST_F(JTE_AArch64, LLVMIRNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(jteA64Obj());
}

TEST_F(JTE_AArch64, NoConstantTrueBranches) {
  verifyNoConstantTrueBranch(jteA64Obj());
}

TEST_F(JTE_AArch64, DecompileSucceeds) {
  auto R = decompileToHighC(jteA64Obj());
  ASSERT_EQ(R.exitCode, 0) << "Decompile failed: " << R.err;
  auto CFile = tmpFile("decompiled_high.c");
  ASSERT_TRUE(fs::exists(CFile));
}

TEST_F(JTE_AArch64, NestedSwitchLifts) {
  auto R = liftToHighIR(jteA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_FALSE(R.out.empty());
}

TEST_F(JTE_AArch64, NarrowGuardUsesTheExactFullRegisterDefinition) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_a64.o",
                         {"narrow_guard_low"}, true);
}

TEST_F(JTE_AArch64, NarrowGuardRejectsChangedOrUnboundedLanes) {
  verifyNarrowGuardLanes(
      fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard_a64.o",
      {"narrow_guard_changed_low", "narrow_guard_changed_full",
       "narrow_guard_unextended"},
      false);
}

TEST_F(JTE_AArch64, SeparatePredecessorGuardsProveTheJoinedSelector) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_a64.o",
                         {"joined_guard"}, true);
}

TEST_F(JTE_AArch64, JoinedGuardsRejectUnboundedOrChangedIncomingPaths) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_a64.o",
                         {"joined_guard_missing", "joined_guard_changed",
                          "joined_guard_unextended"},
                         false);
}

TEST_F(JTE_AArch64, DominatingEqualityKeepsThePredecessorRange) {
  verifyNarrowGuardLanes(
      fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard_a64.o",
      {"joined_after_equality", "joined_after_equality_tight",
       "joined_after_equality_dominating", "joined_after_equality_wide_literal",
       "joined_after_signed", "joined_after_signed_dominating"},
      true);
}

TEST_F(JTE_AArch64, DominatingEqualityRejectsAnUnguardedPredecessor) {
  verifyNarrowGuardLanes(
      fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard_a64.o",
      {"joined_after_equality_missing", "joined_after_signed_missing"}, false);
}

TEST_F(JTE_AArch64, UbfxWCompareBoundsTheClearedHighHalf) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_a64.o",
                         {"ubfx_wcmp_low"}, true);
}

TEST_F(JTE_AArch64, UbfxWCompareRejectsLiveHighBitsAndReplacedIndex) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_a64.o",
                         {"ubfx_wcmp_wide", "ubfx_wcmp_replaced"}, false);
}

TEST_F(JTE_AArch64, GuardedAdrMaskContinuationUsesTheCompare) {
  const auto Object =
      fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard_a64.o";
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::Symbol *Table =
      ImageOrErr->findSymbol("guarded_adr_mask_continues_table");
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 32u);
  const neverd::Section *Section = ImageOrErr->getSectionFor(Table->Addr);
  ASSERT_NE(Section, nullptr);
  EXPECT_TRUE(Section->isExecutable());
  EXPECT_GT(Section->Size, 3u * 4u);
  verifyNarrowGuardLanes(Object, {"guarded_adr_mask_continues"}, true);
}

TEST_F(JTE_AArch64, GuardedAdrMaskContinuationRejectsReplacedIndex) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_a64.o",
                         {"guarded_adr_mask_replaced"}, false);
}

TEST_F(JTE_AArch64, EqualityExclusionInsideRangePublishesTheTable) {
  const auto Object =
      fs::path(TEST_OBJ_DIR) / "test_jumptable_narrow_guard_a64.o";
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  for (const char *Name : {"equality_hole_word", "equality_hole_byte"}) {
    SCOPED_TRACE(Name);
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_EQ(Low.JumpTables.front().SlotIndices,
              (std::vector<uint32_t>{0, 1, 2, 3}));

    llvm::LLVMContext Context;
    neverd::PipelineOptions Options;
    Options.LiftMode = true;
    Options.NoOpt = true;
    Options.EmitDumpOutput = false;
    Options.OnlyFunctionEntries.insert(Function->Addr);
    auto Result = neverd::Pipeline().run(Image, Context, Options);
    ASSERT_TRUE(Result.Error.empty()) << Result.Error;
    ASSERT_NE(Result.LlvmModule, nullptr);
    EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    std::string IR;
    llvm::raw_string_ostream Stream(IR);
    Result.LlvmModule->print(Stream, nullptr);
    const std::string Body = llvmFunctionBody(IR, Name);
    ASSERT_FALSE(Body.empty());
    EXPECT_TRUE(llvmHasSwitchCase(Body, 0)) << Body;
    EXPECT_TRUE(llvmHasSwitchCase(Body, 3)) << Body;
    EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  }
}

TEST_F(JTE_AArch64, AdjacentExclusionsKeepTheIndependentRange) {
  // The two equality exits narrow the reaching values, while the independent
  // unsigned range still proves every access lies in the five-slot table.
  auto Image = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                  "test_jumptable_narrow_guard_a64.o");
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto *Function = Image->findSymbol("equality_hole_adjacent");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image->Arch, Image->Mode));
  neverd::CFGBuilder Builder;
  const auto Low =
      Builder.build(*Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().SlotIndices,
            (std::vector<uint32_t>{0, 1, 2, 3, 4}));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_AArch64, UnboundedEqualityStaysUnresolved) {
  verifyNarrowGuardLanes(fs::path(TEST_OBJ_DIR) /
                             "test_jumptable_narrow_guard_a64.o",
                         {"equality_hole_unbounded"}, false);
}

TEST_F(JTE_AArch64, FieldOffsetReloadSharesItsGuard) {
  verifyFieldOffsetReloads(indexIdentityA64Obj(), {"a64_field_offset_reload"},
                           true);
}

TEST_F(JTE_AArch64, FieldOffsetReloadRejectsChangedAddressAndMemory) {
  verifyFieldOffsetReloads(
      indexIdentityA64Obj(),
      {"a64_field_offset_different", "a64_field_offset_store",
       "a64_field_offset_changed_base", "a64_field_offset_fence"},
      false);
}

TEST_F(JTE_AArch64, MaskBoundRejectsConstantSelectorWithUnreachableProducer) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_constant_selector_unreachable_mask");
  const neverd::Symbol *Table = Image.findSymbol("a64_constant_selector_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 4u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            4)
      << "the regression requires four absolute code-pointer relocations";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  bool SawDeadMask3 = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Opcode == neverd::NdOp::INT_AND)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          SawDeadMask3 |= Op.Inputs[I].isConst() && Op.Inputs[I].Offset == 3;
  ASSERT_TRUE(SawDeadMask3)
      << "the regression requires the unreachable lexical x&3 producer to "
         "be present in LowIR";
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_TRUE(Low.JumpTables.empty())
      << "a literal-zero selector must not borrow four cases from a "
         "disconnected lexical x&3 producer";
}

TEST_F(JTE_AArch64, ModuloBoundRejectsDestructiveDivisionNumerator) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_destructive_udiv_is_not_remainder");
  const neverd::Symbol *Table = Image.findSymbol("a64_destructive_udiv_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            5)
      << "the regression requires five physical code-pointer slots";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  bool SawUnsignedDivision = false;
  bool SawMultiply = false;
  bool SawSubtract = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      SawUnsignedDivision |= Op.Opcode == neverd::NdOp::INT_DIV;
      SawMultiply |= Op.Opcode == neverd::NdOp::INT_MULT;
      SawSubtract |= Op.Opcode == neverd::NdOp::INT_SUB;
    }
  ASSERT_TRUE(SawUnsignedDivision);
  ASSERT_TRUE(SawMultiply);
  ASSERT_TRUE(SawSubtract);
  EXPECT_TRUE(Low.JumpTables.empty())
      << "q-q*N after a destructive UDIV is not an unsigned remainder";
}

TEST_F(JTE_AArch64,
       ModuloBoundReplaysExplicitUnsignedDivisionAcrossFixedPoint) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_explicit_udiv_modulo_lfp");
  const neverd::Symbol *Table =
      Image.findSymbol("a64_explicit_udiv_modulo_lfp_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            5)
      << "the regression requires five physical code-pointer slots";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  size_t AddCount = 0;
  bool SawUnsignedDivision = false;
  bool SawMultiply = false;
  bool SawSubtract = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      AddCount += Op.Opcode == neverd::NdOp::INT_ADD;
      SawUnsignedDivision |= Op.Opcode == neverd::NdOp::INT_DIV;
      SawMultiply |= Op.Opcode == neverd::NdOp::INT_MULT;
      SawSubtract |= Op.Opcode == neverd::NdOp::INT_SUB;
    }
  ASSERT_GT(AddCount, 512u)
      << "the exact producer must sit beyond the expanded graph's flat "
         "proposal prefix";
  ASSERT_TRUE(SawUnsignedDivision);
  ASSERT_TRUE(SawMultiply);
  ASSERT_TRUE(SawSubtract);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 5u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_AArch64, ModuloBoundReplaysIneligibleConditionalSignedOldTargets) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_ineligible_sdiv_old_targets");
  const neverd::Symbol *Table =
      Image.findSymbol("a64_ineligible_sdiv_old_targets_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 65u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            65);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_SDIV));
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_MULT));
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_SUB));
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  ASSERT_EQ(Low.JumpTables.front().Targets.size(), 5u);
  EXPECT_EQ(std::set<neverd::va_t>(Low.JumpTables.front().Targets.begin(),
                                   Low.JumpTables.front().Targets.end())
                .size(),
            5u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_AArch64,
       ModuloBoundRejectsIneligibleConditionalSignedOldTargetEscape) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_ineligible_sdiv_old_target_escape");
  const neverd::Symbol *Table =
      Image.findSymbol("a64_ineligible_sdiv_old_target_escape_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 65u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            65);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_SDIV));
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_MULT));
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_SUB));
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_AArch64, ModuloBoundRejectsInexactExplicitDivisionRecipes) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  struct Negative {
    const char *Function;
    const char *Table;
    size_t Slots;
  };
  constexpr Negative Cases[] = {
      {"a64_explicit_sdiv_not_unsigned_modulo",
       "a64_explicit_sdiv_not_unsigned_modulo_table", 5},
      {"a64_explicit_udiv_foreign_dividend",
       "a64_explicit_udiv_foreign_dividend_table", 5},
      {"a64_explicit_udiv_wrong_divisor",
       "a64_explicit_udiv_wrong_divisor_table", 5},
      {"a64_explicit_udiv_wrong_multiplier",
       "a64_explicit_udiv_wrong_multiplier_table", 7},
  };

  for (const Negative &Case : Cases) {
    const neverd::Symbol *Function = Image.findSymbol(Case.Function);
    const neverd::Symbol *Table = Image.findSymbol(Case.Table);
    ASSERT_NE(Function, nullptr) << Case.Function;
    ASSERT_NE(Table, nullptr) << Case.Table;
    ASSERT_EQ(Table->Size, Case.Slots * 8u) << Case.Table;
    EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                            Image.CodePtrRelocSlots.end(),
                            [&](neverd::va_t Slot) {
                              return Slot >= Table->Addr &&
                                     Slot < Table->Addr + Table->Size;
                            }),
              Case.Slots)
        << Case.Table;

    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_TRUE(Low.JumpTables.empty()) << Case.Function;
  }
}

TEST_F(JTE_AArch64, ModuloBoundRejectsExplicitDivisionLateInteriorEdge) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_explicit_udiv_late_interior");
  const neverd::Symbol *Table =
      Image.findSymbol("a64_explicit_udiv_late_interior_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 6u * 8u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_DIV));
  EXPECT_TRUE(Low.JumpTables.empty())
      << "a newly authorized predecessor into the middle of the exact recipe "
         "must invalidate full-graph replay";
}

TEST_F(JTE_AArch64, ModuloBoundRejectsExplicitDivisionLateSelectorEscape) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_explicit_udiv_late_selector_escape");
  const neverd::Symbol *Table =
      Image.findSymbol("a64_explicit_udiv_late_selector_escape_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 5u * 8u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INT_DIV));
  EXPECT_TRUE(Low.JumpTables.empty())
      << "full selector-domain replay must reject an authorized case that "
         "escapes [0,N)";
}

TEST_F(JTE_AArch64, CompactIndexAcceptsExplicitWToXZeroExtension) {
  auto R = liftToLLVMIRUnopt(indexIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = llvmFunctionBody(R.out, "a64_compact_explicit_zext");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 0)) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 1)) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 2)) << Body;
  EXPECT_EQ(Body.find("ret i64 399"), std::string::npos) << Body;
  expectSwitchNotOnLoadedEntry(Body, "i8");
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  auto Run = runPipelineWithEvidenceBudget(
      *ImageOrErr, neverd::limits::kMaxJumpTableEvidenceWork);
  ASSERT_TRUE(Run.Result.Success) << Run.Result.Error;
  const neverd::LowFunc *Function =
      findLowFunction(Run.Result, "a64_compact_explicit_zext");
  ASSERT_NE(Function, nullptr);
  ASSERT_FALSE(Function->JumpTables.empty());
  ASSERT_FALSE(Function->JumpTables.front().SelectorUseRefs.empty());
  EXPECT_TRUE(std::all_of(Function->JumpTables.front().SelectorUseRefs.begin(),
                          Function->JumpTables.front().SelectorUseRefs.end(),
                          [](const neverd::JumpTableSelectorUseRef &Ref) {
                            return Ref.ExpectedSize == 4;
                          }));
}

// GCC's compact switch loads the entry back into the index register, turns
// the table base register into the anchor, and reads each entry as a signed
// offset, so a case may precede the anchor.  A halfword entry the dispatch
// truncates to its low byte encodes no table.
TEST_F(JTE_AArch64, GCCCompactSignedEntriesMayPrecedeTheAnchor) {
  auto ImageOrErr = neverd::loadBinary(gccCompactA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  for (const char *Name : {"a64_gcc_compact_byte", "a64_gcc_compact_half",
                           "a64_gcc_compact_x_index"}) {
    SCOPED_TRACE(Name);
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    const neverd::va_t Before = Function->Addr + 0x20;
    const neverd::va_t Anchor = Function->Addr + 0x28;
    const neverd::va_t After = Function->Addr + 0x30;
    EXPECT_EQ(Low.JumpTables.front().Targets,
              (std::vector<neverd::va_t>{Anchor, Before, After, Before}));
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  }
  const neverd::Symbol *Truncated =
      Image.findSymbol("a64_gcc_compact_truncated");
  ASSERT_NE(Truncated, nullptr);
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Truncated->Addr, Truncated->Name);
  EXPECT_TRUE(Low.JumpTables.empty());

  auto R = liftToLLVMIRUnopt(gccCompactA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_gcc_compact_byte");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (int Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Body;
}

TEST_F(JTE_AArch64, GCCCompactGuardBoundsTheStorageItReads) {
  auto ImageOrErr = neverd::loadBinary(gccCompactA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const neverd::Symbol *Function =
      Image.findSymbol("a64_gcc_compact_guarded_call");
  ASSERT_NE(Function, nullptr);
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const neverd::va_t Anchor = Function->Addr + 0x2c;
  const neverd::va_t Four = Function->Addr + 0x34;
  const neverd::va_t Abort = Function->Addr + 0x3c;
  const neverd::va_t Eight = Function->Addr + 0x40;
  EXPECT_EQ(Low.JumpTables.front().Targets,
            (std::vector<neverd::va_t>{Eight, Abort, Anchor, Four, Eight}));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

// zlib's inflate as GCC compiles it: a 31-mode state loop that dispatches
// through `ldrh w0, [x0, w1, uxtw #1]`, while its cases keep updating the
// 64-bit bit buffer. The table is the first object in .rodata; each halfword
// is the case's distance in instructions from the anchor after `br`.
TEST_F(JTE_AArch64, ZlibInflateDispatchReachesEveryMode) {
  auto ImageOrErr = neverd::loadBinary(gccInflateA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const neverd::Symbol *Function = Image.findSymbol("inflate");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  constexpr size_t Modes = 31;
  ASSERT_NE(Rodata, nullptr);
  ASSERT_GE(Rodata->Data.size(), Modes * 2);

  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const neverd::JumpTable &Table = Low.JumpTables.front();
  EXPECT_EQ(Table.BaseAddr, Rodata->VA);
  std::vector<neverd::va_t> Expected;
  const neverd::va_t Anchor = Table.InsnAddr + 4;
  for (size_t Mode = 0; Mode < Modes; ++Mode) {
    const auto Entry = static_cast<int16_t>(Rodata->Data[2 * Mode] |
                                            (Rodata->Data[2 * Mode + 1] << 8));
    Expected.push_back(Anchor + static_cast<int64_t>(Entry) * 4);
  }
  EXPECT_EQ(Table.Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

// `byte_loop` masks each opcode to a byte and dispatches through a 256-entry
// compact table. A second mask sits after the dispatch: the loop head skips a
// zero opcode by branching there, and that block fetches the next opcode,
// masks it and jumps back. Both masks produce the index, so the table keeps
// all 256 entries.
TEST_F(JTE_AArch64, MaskAfterTheDispatchBoundsAByteTable) {
  auto ImageOrErr = neverd::loadBinary(byteLoopA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("byte_loop");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  constexpr size_t Opcodes = 256;
  ASSERT_NE(Rodata, nullptr);
  ASSERT_GE(Rodata->Data.size(), Opcodes * 2);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const neverd::JumpTable &Table = Low.JumpTables.front();
  EXPECT_EQ(Table.BaseAddr, Rodata->VA);
  std::vector<neverd::va_t> Expected;
  const neverd::va_t Anchor = Table.InsnAddr + 4;
  for (size_t Opcode = 0; Opcode < Opcodes; ++Opcode) {
    const auto Entry = static_cast<int16_t>(
        Rodata->Data[2 * Opcode] | (Rodata->Data[2 * Opcode + 1] << 8));
    Expected.push_back(Anchor + static_cast<int64_t>(Entry) * 4);
  }
  EXPECT_EQ(Table.Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_AArch64, BitClampRequiresABoundedIdenticalProgramCounter) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_jumptable_bit_clamp_a64.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  const auto Check = [&](const char *Name, bool ExpectTable) {
    SCOPED_TRACE(Name);
    const auto *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(Image, Decoder, Function->Addr, Name);
    if (!ExpectTable) {
      EXPECT_TRUE(Low.JumpTables.empty());
      return;
    }
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    const auto &Table = Low.JumpTables.front();
    ASSERT_EQ(Table.Targets.size(), 5u);
    for (unsigned I = 0; I != 5; ++I)
      EXPECT_EQ(Table.Targets[I], Table.InsnAddr + 4 + 8 * I);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  };
  for (const char *Name : {"byte_clamp", "first_add", "later_add"})
    Check(Name, true);
  for (const char *Name :
       {"unrelated_counter", "overrun_counter", "wrong_mask", "writable_bytes",
        "narrowed_counter", "first_unrelated", "first_overrun",
        "replaced_counter", "first_writable", "later_writable"})
    Check(Name, false);
}

// `masked_lane_dispatch` bounds `w1 & 0xf` with `cmp w8, #0xc; b.hi`, then
// indexes its 13-entry table with `x1 & 0xf`, computed again from the whole
// register. The guard's 32-bit mask is the low half of that index, so the
// table keeps the guard's 13 entries, not the 16 the mask allows: the words
// after the table are no entries.
// `full_lane_zext_dispatch` compares raw w0, then indexes with
// `x0 & 0xffffffff` after w0 is overwritten.  The mask keeps the whole
// compared lane, so the table keeps the guard's 13 entries.  A raw X index
// leaves the high half unbounded, and a mask of a different register is not
// the compared lane.
static bool expectRelativeWordTable(const neverd::BinaryImage &Image,
                                    const char *FunctionName, bool Recovered,
                                    size_t Entries = 13) {
  const neverd::Symbol *Function = Image.findSymbol(FunctionName);
  if (!Function) {
    ADD_FAILURE() << FunctionName;
    return false;
  }
  neverd::Decoder Decoder;
  if (!Decoder.init(Image.Arch, Image.Mode)) {
    ADD_FAILURE() << FunctionName;
    return false;
  }
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  if (!Recovered) {
    EXPECT_TRUE(Low.JumpTables.empty()) << FunctionName;
    return Low.JumpTables.empty();
  }
  if (Low.JumpTables.size() != 1u) {
    ADD_FAILURE() << FunctionName << " tables " << Low.JumpTables.size();
    return false;
  }
  const neverd::JumpTable &Table = Low.JumpTables.front();
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < Entries; ++Case) {
    const uint8_t *Bytes = Image.readVA(Table.BaseAddr + Case * 4, 4);
    if (!Bytes) {
      ADD_FAILURE() << FunctionName;
      return false;
    }
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Table.BaseAddr + static_cast<int64_t>(Entry));
  }
  EXPECT_EQ(Table.Targets, Expected) << FunctionName;
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty()) << FunctionName;
  return Table.Targets == Expected && Low.UnsafeIndirectBranchAddresses.empty();
}

TEST_F(JTE_AArch64, FullLaneMaskIsTheZeroExtendedComparedLane) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "full_lane_zext_dispatch", true));
}

TEST_F(JTE_AArch64, RawXIndexIsNotBoundedByAWCompare) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "raw_x_index_dispatch", false));
}

TEST_F(JTE_AArch64, FullLaneMaskOfAnotherRegisterIsNotTheComparedLane) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "other_reg_mask_dispatch", false));
}

// `ubfx w8, w0, #16, #8; cmp w8, #2` then a second `ubfx x8, x0, #16, #8`
// index the same field. The X extract is the W extract. A different bit
// position, or a write of the source between the extracts, stays unresolved.
TEST_F(JTE_AArch64, ReextractedUnsignedFieldIsTheComparedLane) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "reextract_ubfx_dispatch", true, 3));
}

TEST_F(JTE_AArch64, DifferentUnsignedFieldIsNotTheComparedExtract) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(expectRelativeWordTable(*ImageOrErr, "reextract_ubfx_other_field",
                                      false, 3));
}

TEST_F(JTE_AArch64, SourceWriteBetweenExtractsIsNotTheComparedField) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(expectRelativeWordTable(
      *ImageOrErr, "reextract_ubfx_clobbered_source", false, 3));
}

// `and w19, w0, #0x18` then, in the successor and after a call, `lsr w8, w19,
// #3` is the dense index 0..3. The case labels are those shifted slots. A
// mask whose shifted domain is wider than the table, an arithmetic shift of a
// live sign bit, or a write of the masked register stays unresolved.
TEST_F(JTE_AArch64, ShiftedMaskIsTheDenseIndex) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "shifted_mask_dispatch", true, 4));

  const neverd::Symbol *Function =
      ImageOrErr->findSymbol("shifted_mask_dispatch");
  ASSERT_TRUE(Function);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const std::vector<int64_t> Labels = Low.JumpTables.front().CaseLabels;
  if (!Labels.empty())
    EXPECT_EQ(Labels, (std::vector<int64_t>{0, 1, 2, 3}));
}

TEST_F(JTE_AArch64, WiderShiftedMaskIsNotTheTable) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(expectRelativeWordTable(*ImageOrErr, "shifted_mask_wide_dispatch",
                                      false, 4));
}

TEST_F(JTE_AArch64, SignedShiftOfMaskIsNotTheIndex) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(expectRelativeWordTable(
      *ImageOrErr, "shifted_mask_signed_dispatch", false, 2));
}

TEST_F(JTE_AArch64, WriteBeforeShiftIsNotTheMaskedIndex) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(expectRelativeWordTable(
      *ImageOrErr, "shifted_mask_clobbered_dispatch", false, 4));
}

// `lsr w8, w0, #30` is exactly 0..3 with no compare and no mask. A loaded
// word has the same width; an AND of its low bits is a different value.
// An arithmetic shift, a remainder wider than the four real entries, a
// shift of a one-bit mask, or a later write of the index stays unresolved.
TEST_F(JTE_AArch64, FullWidthLogicalShiftIsTheDenseIndex) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(expectRelativeWordTable(*ImageOrErr, "full_width_shift_dispatch",
                                      true, 4));

  const neverd::Symbol *Function =
      ImageOrErr->findSymbol("full_width_shift_dispatch");
  ASSERT_TRUE(Function);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const std::vector<int64_t> Labels = Low.JumpTables.front().CaseLabels;
  if (!Labels.empty())
    EXPECT_EQ(Labels, (std::vector<int64_t>{0, 1, 2, 3}));
}

TEST_F(JTE_AArch64, LoadedFullWidthShiftKeepsThePayloadMaskOffTheIndex) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::Symbol *Function =
      ImageOrErr->findSymbol("full_width_shift_load_dispatch");
  ASSERT_TRUE(Function);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().SlotIndices,
            (std::vector<uint32_t>{0, 1, 2, 3}));
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 4u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  const std::vector<int64_t> Labels = Low.JumpTables.front().CaseLabels;
  if (!Labels.empty())
    EXPECT_EQ(Labels, (std::vector<int64_t>{0, 1, 2, 3}));
}

TEST_F(JTE_AArch64, ArithmeticAndWiderShiftsStayUnresolved) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(expectRelativeWordTable(
      *ImageOrErr, "full_width_shift_asr_dispatch", false, 4));
  EXPECT_TRUE(expectRelativeWordTable(
      *ImageOrErr, "full_width_shift_wide_dispatch", false, 4));
  EXPECT_TRUE(expectRelativeWordTable(
      *ImageOrErr, "full_width_shift_clobber_dispatch", false, 4));
}

// `and w8, w0, #0x80000000; lsr w8, w8, #30` is {0, 2}, not the four values
// of an unmasked `lsr #30`. The full-width certificate must not fill the hole.
TEST_F(JTE_AArch64, ShiftOfAOneBitMaskKeepsTheHole) {
  auto ImageOrErr = neverd::loadBinary(fullLaneZextA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::Symbol *Function =
      ImageOrErr->findSymbol("full_width_shift_hole_dispatch");
  ASSERT_TRUE(Function);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(ImageOrErr->Arch, ImageOrErr->Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(*ImageOrErr, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().SlotIndices, (std::vector<uint32_t>{0, 2}));
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 2u);
  const std::vector<int64_t> Labels = Low.JumpTables.front().CaseLabels;
  if (!Labels.empty())
    EXPECT_EQ(Labels, (std::vector<int64_t>{0, 2}));
}

// The table base stays in x20.  One case saves it, clobbers it, calls a
// function that returns, restores it, and branches back to the dispatch.
// The restored register is the same address, so the guarded three entries
// stay.  Restoring a different register does not make that value the base.
TEST_F(JTE_AArch64, PlainBackedgeKeepsACarriedTableBase) {
  auto ImageOrErr = neverd::loadBinary(savedBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "plain_backedge_dispatch", true, 3));
}

TEST_F(JTE_AArch64, MultipleRestoresRetainTheOriginalCycleLane) {
  auto ImageOrErr = neverd::loadBinary(savedBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "same_restores_dispatch", true, 3));
  EXPECT_TRUE(expectRelativeWordTable(*ImageOrErr, "mixed_restores_dispatch",
                                      false, 3));
}

TEST_F(JTE_AArch64, NestedSaveLoopMustRestoreTheOuterTableBase) {
  auto ImageOrErr = neverd::loadBinary(savedBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "nested_saved_dispatch", true, 3));
  EXPECT_TRUE(expectRelativeWordTable(*ImageOrErr, "nested_foreign_dispatch",
                                      false, 3));
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "nested_update_dispatch", false, 3));
}

TEST_F(JTE_AArch64, SavedBaseSurvivesAReturningCall) {
  auto ImageOrErr = neverd::loadBinary(savedBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "saved_base_dispatch", true, 3));
}

TEST_F(JTE_AArch64, RestoringAnotherRegisterIsNotTheTableBase) {
  auto ImageOrErr = neverd::loadBinary(savedBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "foreign_base_dispatch", false, 3));
}

// The save and the restore are in different blocks.  The token has to cross
// that boundary, and a branch that restores another register still does not.
TEST_F(JTE_AArch64, SavedBaseSurvivesABranchAndCall) {
  auto ImageOrErr = neverd::loadBinary(savedBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(expectRelativeWordTable(*ImageOrErr, "saved_base_split_dispatch",
                                      true, 3));
}

TEST_F(JTE_AArch64, RestoringAnotherRegisterAcrossABranchIsNotTheTableBase) {
  auto ImageOrErr = neverd::loadBinary(savedBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "foreign_split_dispatch", false, 3));
}

TEST_F(JTE_AArch64, MaskedGuardMayRecomputeIntoADifferentRegister) {
  auto ImageOrErr = neverd::loadBinary(maskedLaneA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "other_lane_dispatch", true, 3));
  EXPECT_TRUE(expectRelativeWordTable(*ImageOrErr, "changed_source_dispatch",
                                      false, 3));
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "changed_mask_dispatch", false, 3));
}

TEST_F(JTE_AArch64, MaskedGuardMayUseACopiedSource) {
  auto ImageOrErr = neverd::loadBinary(maskedLaneA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "saved_source_dispatch", true, 3));
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "wrong_source_dispatch", false, 3));
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "changed_copy_dispatch", false, 3));
}

TEST_F(JTE_AArch64, JoinedFlagsMustProveTheEntireDenseSelector) {
  auto ImageOrErr = neverd::loadBinary(maskedLaneA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "dense_flags_dispatch", true, 8));
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "wide_flags_dispatch", false, 8));
  EXPECT_TRUE(
      expectRelativeWordTable(*ImageOrErr, "sparse_flags_dispatch", false, 8));
}

TEST_F(JTE_AArch64, MaskedLaneGuardBoundsAWideMaskIndex) {
  auto ImageOrErr = neverd::loadBinary(maskedLaneA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function = Image.findSymbol("masked_lane_dispatch");
  ASSERT_NE(Function, nullptr);
  const neverd::Section *Rodata = nullptr;
  for (const neverd::Section &Section : Image.Sections)
    if (Section.Name == ".rodata")
      Rodata = &Section;
  ASSERT_NE(Rodata, nullptr);
  std::vector<neverd::va_t> Expected;
  for (size_t Case = 0; Case < 13; ++Case) {
    const uint8_t *Bytes = Image.readVA(Rodata->VA + Case * 4, 4);
    ASSERT_NE(Bytes, nullptr);
    int32_t Entry = 0;
    std::memcpy(&Entry, Bytes, sizeof(Entry));
    Expected.push_back(Rodata->VA + static_cast<int64_t>(Entry));
  }

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().BaseAddr, Rodata->VA);
  EXPECT_EQ(Low.JumpTables.front().Targets, Expected);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

static fs::path twoTableSelectA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_twotable_select_a64.o";
}

static fs::path twoTableSelectOpenA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_twotable_select_open_a64.o";
}

// `tb = (w1 & 1) ? A : B; goto *tb[idx]` reads its table with one original
// register-offset load, which scales the raw index itself.  The merged switch
// dispatches on that slot index: positions 0..3 are the lower table, 4..7 the
// higher one, and the higher table adds its distance in slots, not bytes.
TEST_F(JTE_AArch64, TwoTableSelectThroughAnOriginalLoadMergesBothTables) {
  auto ImageOrErr = neverd::loadBinary(twoTableSelectA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  struct Form {
    const char *Name;
    // The SELECT's true input is the higher table.
    bool HigherIsTrue;
    uint16_t IndexBytes;
  };
  for (const Form &F : {Form{"twotable_select_uxtw", false, 4},
                        Form{"twotable_select_sxtw", false, 4},
                        Form{"twotable_select_xlsl", false, 8},
                        Form{"twotable_select_swapped", true, 4}}) {
    SCOPED_TRACE(F.Name);
    const neverd::Symbol *Function = Image.findSymbol(F.Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    const neverd::JumpTable &Table = Low.JumpTables.front();
    EXPECT_TRUE(Table.TwoTableSelect);
    EXPECT_FALSE(Table.PreScaledIndex);
    EXPECT_EQ(Table.EntrySize, 8u);
    EXPECT_EQ(Table.TwoTableOffset, 4u);
    EXPECT_EQ(Table.TwoTableHiPositive, F.HigherIsTrue);
    ASSERT_EQ(Table.StorageRanges.size(), 2u);
    EXPECT_EQ(Table.StorageRanges[0].PhysicalSlotCount, 4u);
    EXPECT_EQ(Table.StorageRanges[1].PhysicalSlotCount, 4u);
    EXPECT_EQ(Table.StorageRanges[1].BaseAddr,
              Table.StorageRanges[0].BaseAddr + 4 * 8);
    // The dispatch is nine instructions; the eight two-instruction case
    // bodies follow it in table order, the lower table's four first.
    ASSERT_EQ(Table.Targets.size(), 8u);
    EXPECT_EQ(Table.Targets.front(), Function->Addr + 9 * 4);
    for (size_t K = 1; K < Table.Targets.size(); ++K)
      EXPECT_EQ(Table.Targets[K], Table.Targets[K - 1] + 8);
    // Positional labels: the selector is a slot index.
    EXPECT_TRUE(Table.CaseLabels.empty());
    ASSERT_TRUE(Table.CompositeSelectorUseRef.has_value());
    const neverd::JumpTableCompositeSelectorUseRef &Recipe =
        *Table.CompositeSelectorUseRef;
    EXPECT_EQ(Recipe.ByteIndex.ExpectedOpcode, neverd::NdOp::INTRINSIC);
    EXPECT_EQ(Recipe.ByteIndex.Role,
              neverd::JumpTableSelectorUseRef::ValueRole::Input);
    EXPECT_EQ(Recipe.ByteIndex.ExpectedSize, F.IndexBytes);
    EXPECT_EQ(Recipe.ResultSize, F.IndexBytes);
    EXPECT_EQ(Recipe.Condition.ExpectedOpcode, neverd::NdOp::SELECT);
    EXPECT_EQ(Recipe.TrueOffset, F.HigherIsTrue ? 4u : 0u);
    EXPECT_EQ(Recipe.FalseOffset, F.HigherIsTrue ? 0u : 4u);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  }
}

// Each of these forms misses one proof the merged switch needs: a selector
// domain no mask proves, a mask wider than either table, a SELECT input that
// is no table, a base that is not the SELECT's result, and a load that does
// not scale its index by the entry width.  The indirect branch stays
// unresolved; no half of the dispatch is published as a single table.
TEST_F(JTE_AArch64, TwoTableSelectThroughAnOriginalLoadKeepsUnprovedFormsOpen) {
  auto ImageOrErr = neverd::loadBinary(twoTableSelectOpenA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  for (const char *Name :
       {"twotable_select_shift_bound", "twotable_select_wide_mask",
        "twotable_select_runtime_arm", "twotable_select_moved_base",
        "twotable_select_unscaled"}) {
    SCOPED_TRACE(Name);
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Function->Name);
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  }
}

// The lifted switch has one case per slot of the merged run and adds the
// higher table's four slots through the SELECT's own condition.
TEST_F(JTE_AArch64, TwoTableSelectThroughAnOriginalLoadLiftsToOneSwitch) {
  auto LLVM = liftToLLVMIRUnopt(twoTableSelectA64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  for (const char *Name : {"twotable_select_uxtw", "twotable_select_sxtw",
                           "twotable_select_xlsl", "twotable_select_swapped"}) {
    SCOPED_TRACE(Name);
    const std::string Body = llvmFunctionBody(LLVM.out, Name);
    ASSERT_FALSE(Body.empty()) << LLVM.out;
    const auto Condition = llvmSwitchConditionToken(Body);
    ASSERT_TRUE(Condition) << Body;
    EXPECT_TRUE(llvmSSAValueDependsOn(Body, *Condition, "%arg0"))
        << "the merged selector keeps the load's raw index\n"
        << Body;
    EXPECT_TRUE(llvmSSAValueDependsOn(Body, *Condition, "%arg1"))
        << "the merged selector keeps the table-select condition\n"
        << Body;
    for (unsigned Case = 0; Case < 8; ++Case)
      EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
    EXPECT_FALSE(llvmHasSwitchCase(Body, 8)) << Body;
    EXPECT_FALSE(llvmHasSwitchCase(Body, 32))
        << "a byte offset is not this selector's coordinate\n"
        << Body;
  }
}

TEST_F(JTE_AArch64, CompactModuloDropsOlderReusedZeroExtension) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_compact_mod17_reused_zext");
  const neverd::Symbol *Table =
      Image.findSymbol("a64_compact_mod17_reused_zext_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 17u);

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  size_t ReusedLaneExtensions = 0;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops)
      if (Op.Opcode == neverd::NdOp::INT_ZEXT && Op.Output.isReg() &&
          Op.Output.Offset == 0x50 && Op.Output.Size == 8 &&
          Op.NumInputs >= 1 && Op.Inputs[0].isReg() &&
          Op.Inputs[0].Offset == 0x50 && Op.Inputs[0].Size == 4)
        ++ReusedLaneExtensions;
  ASSERT_GE(ReusedLaneExtensions, 2u)
      << "the fixture must retain both the stale quotient extension and the "
         "reaching remainder extension";
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 17u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_AArch64, NarrowGuardProvesPrivateReloadAcrossOrderedBackedges) {
  auto Image = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image->Arch, Image->Mode));
  const auto build = [&](const neverd::Symbol &Function) {
    neverd::CFGBuilder Builder;
    return Builder.build(*Image, Decoder, Function.Addr, Function.Name);
  };
  for (const char *Name :
       {"a64_private_spill", "a64_second_spill", "a64_lse_spill"}) {
    SCOPED_TRACE(Name);
    const auto *Function = Image->findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    const auto Low = build(*Function);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    const auto &Table = Low.JumpTables.front();
    EXPECT_EQ(Table.Targets.size(), 3u);
    EXPECT_EQ(Table.AuthenticatedTableLoads.size(), 1u);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    EXPECT_TRUE(Low.hasCompleteLiftCoverage());
    EXPECT_TRUE(lowFunctionHasIntrinsic(Low, neverd::Intrinsic::A64_Ldxr));
    EXPECT_TRUE(lowFunctionHasIntrinsic(Low, neverd::Intrinsic::A64_Stlxr));
    if (std::string_view(Name) == "a64_lse_spill")
      EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::ATOMIC_ADD));
  }
  for (const char *Name :
       {"a64_wide_spill", "a64_escaped_spill", "a64_overwritten_spill",
        "a64_maybe_overwritten_spill", "a64_lse_alias", "a64_lse_maybe_alias",
        "a64_lse_wide"}) {
    SCOPED_TRACE(Name);
    const auto *Function = Image->findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    const auto Low = build(*Function);
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  }
}

TEST_F(JTE_AArch64, CompactIndexFollowsExactFrameSpillReload) {
  auto R = liftToLLVMIRUnopt(indexIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = llvmFunctionBody(R.out, "a64_compact_spill_reload");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 0)) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 1)) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 2)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
  expectSwitchNotOnLoadedEntry(Body, "i8");
}

TEST_F(JTE_AArch64, CompactIndexRejectsAtomicFrameOverwrite) {
  auto R = liftToLLVMIRUnopt(indexIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = llvmFunctionBody(R.out, "a64_compact_atomic_overwrite");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 0)) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 1)) << Body;
  EXPECT_EQ(Body.find("i64 2, label"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 1599"), std::string::npos) << Body;
  expectSwitchNotOnLoadedEntry(Body, "i8");
}

TEST_F(JTE_AArch64, StaleWRegisterAliasDoesNotEscapeWritableTable) {
  auto R = liftToLLVMIRUnopt(indexIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_writable_arg_alias_clobber");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("switch i"), std::string::npos) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 0)) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 1)) << Body;
  EXPECT_NE(Body.find("neverd.address.load"), std::string::npos) << Body;
}

TEST_F(JTE_AArch64, GuardedWritebackKillsTableAddressOnlyOnFallthrough) {
  auto Image = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const auto *Function = Image->findSymbol("a64_writable_arg_alias_clobber");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image->Arch, Image->Mode));
  neverd::CFGBuilder Builder;
  const auto Owner =
      Builder.build(*Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Owner.JumpTables.size(), 1u);
  const auto &Table = Owner.JumpTables.front();

  // X0 holds a writable table address. Reading a patch selector is not
  // a call. Only the skip path can still pass the old value to one.
  neverd::LowFunc User;
  User.Entry = Function->Addr + Function->Size;
  User.Blocks.resize(3);
  auto &Head = User.Blocks[0];
  auto &Next = User.Blocks[1];
  auto &Skip = User.Blocks[2];
  Head.Id = 0;
  Head.StartAddr = User.Entry;
  Head.EndAddr = User.Entry + 8;
  Head.Succs = {1, 2};
  Next.Id = 1;
  Next.StartAddr = Head.EndAddr;
  Next.EndAddr = Next.StartAddr + 4;
  Next.Preds = {0};
  Skip.Id = 2;
  Skip.StartAddr = Next.EndAddr;
  Skip.EndAddr = Skip.StartAddr + 4;
  Skip.Preds = {0};

  const auto &TRI = neverd::getTargetRegInfo(Image->Arch);
  neverd::LowOp Base;
  Base.Addr = User.Entry;
  Base.Opcode = neverd::NdOp::COPY;
  Base.Output = neverd::NdVar::reg(TRI.IntParamRegs.front(), 8);
  Base.addInput(neverd::NdVar::dataAddress(Table.BaseAddr, 8));
  neverd::LowOp Write;
  Write.Addr = User.Entry + 4;
  Write.Opcode = neverd::NdOp::SUBBYTES;
  Write.Output = Base.Output;
  Write.addInput(neverd::NdVar::tmp(0x20000, 16));
  Write.addInput(neverd::NdVar::scalar(0, 4));
  Head.Ops = {Write};
  neverd::AArch64LinuxAlternative Alt{};
  Alt.Site = Write.Addr;
  Alt.Replacement = Skip.StartAddr;
  Alt.Size = 4;
  neverd::liftLinuxAlternative(Alt, Head.Ops);
  Head.Ops.insert(Head.Ops.begin(), Base);
  Head.InstructionBoundaries = {
      {.Address = Base.Addr, .Size = 4, .OpCount = 1},
      {.Address = Write.Addr,
       .Size = 4,
       .FirstOp = 1,
       .OpCount = Head.Ops.size() - 1,
       .ControlFlags = neverd::LowInstructionControlFlag::InstructionGuard}};
  neverd::LowOp Call;
  Call.Addr = Next.StartAddr;
  Call.Opcode = neverd::NdOp::CALL;
  Call.addInput(neverd::NdVar::codeAddress(Function->Addr, 8));
  Next.Ops = {Call};
  auto check = [&](bool Escapes) {
    const auto Result =
        neverd::pipeline_detail::arbitrateModuleJumpTablesForTesting(
            *Image, {Owner, User});
    ASSERT_TRUE(Result.AnalysisComplete);
    EXPECT_EQ(Result.UnsafeBranches.contains(Table.InsnAddr), Escapes);
  };
  check(false);
  Call.Addr = Skip.StartAddr;
  Skip.Ops = {Call};
  check(true);

  // An outer guard can reach the call without executing the inner write.
  Skip.Ops.clear();
  auto Outer = Head.Ops[Head.Ops.size() - 2];
  Outer.Inputs[0].Offset = Next.StartAddr;
  Head.Ops.insert(Head.Ops.end() - 2, Outer);
  ++Head.InstructionBoundaries.back().OpCount;
  check(true);

  // If skip and fallthrough coincide there is no edge-local kill.
  Head.Ops.erase(Head.Ops.end() - 3);
  --Head.InstructionBoundaries.back().OpCount;
  Head.Ops[Head.Ops.size() - 2].Inputs[0].Offset = Next.StartAddr;
  Head.Succs = {Next.Id};
  Skip.Preds.clear();
  check(true);
}

TEST_F(JTE_AArch64, CheckedIndexedLoadsKeepReadAndEscapeEffectsDistinct) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_writable_arg_alias_clobber");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Owner =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Owner.JumpTables.size(), 1u);
  const neverd::JumpTable &Table = Owner.JumpTables.front();
  ASSERT_EQ(Table.AuthenticatedTableLoads.size(), 1u);
  const auto &Occurrence = Table.AuthenticatedTableLoads.front();
  const neverd::LowOp *Load = nullptr;
  for (const auto &Block : Owner.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Addr == Occurrence.Addr && Op.Seq == Occurrence.Seq)
        Load = &Op;
  ASSERT_NE(Load, nullptr);
  ASSERT_EQ(Load->Opcode, neverd::NdOp::INTRINSIC);
  ASSERT_EQ(Load->NumInputs, 4u);

  auto arbitrate = [&](const std::vector<neverd::LowFunc> &Functions) {
    return neverd::pipeline_detail::arbitrateModuleJumpTablesForTesting(
        Image, Functions);
  };
  const auto Safe = arbitrate({Owner});
  ASSERT_TRUE(Safe.AnalysisComplete);
  EXPECT_TRUE(Safe.UnsafeBranches.empty());

  // A separate reader retains the table's relocation mirrors, but does not
  // authorize a write or an escape merely by reading through its address.
  neverd::LowFunc Reader;
  Reader.Entry = 0x800000;
  Reader.Name = "independent_checked_table_reader";
  neverd::LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = Reader.Entry;
  Block.EndAddr = Reader.Entry + 12;
  neverd::LowOp Base;
  Base.Addr = Reader.Entry;
  Base.Seq = 0;
  Base.Opcode = neverd::NdOp::COPY;
  Base.Output = Load->Inputs[1];
  Base.NumInputs = 1;
  Base.Inputs[0] = neverd::NdVar::dataAddress(Table.BaseAddr, 8);
  Block.Ops.push_back(Base);
  neverd::LowOp Read = *Load;
  Read.Addr = Reader.Entry + 4;
  Block.Ops.push_back(Read);
  Reader.Blocks.push_back(std::move(Block));
  const auto Independent = arbitrate({Owner, Reader});
  ASSERT_TRUE(Independent.AnalysisComplete);
  EXPECT_TRUE(Independent.UnsafeBranches.empty());
  EXPECT_TRUE(Independent.ProtectedRelocationSlots.count(Table.BaseAddr));
  EXPECT_TRUE(Independent.ProtectedRelocationSlots.count(Table.BaseAddr + 8));

  // An original indexed store cannot acquire the validated read-only
  // contract. Its write through the writable table keeps the branch unsafe.
  auto Writer = Reader;
  auto &Write = Writer.Blocks.front().Ops.back();
  Write.Output = neverd::NdVar{};
  Write.Output.Size = 0;
  Write.Inputs[0].Offset =
      static_cast<uint64_t>(neverd::Intrinsic::A64_StoreRegisterOffset);
  Write.Inputs[3].Offset &= ~kOriginalTableStoreLoadBit;
  Write.addInput(neverd::NdVar::scalar(0, Image.getPointerSize()));
  ASSERT_TRUE(neverd::lowAArch64AddressMemoryShapeIsValid(Write));
  const auto Written = arbitrate({Owner, Writer});
  ASSERT_TRUE(Written.AnalysisComplete);
  EXPECT_TRUE(Written.UnsafeBranches.count(Table.InsnAddr));

  // A checked read of a private spill does not escape the spill's address,
  // but a pointer read from it can still escape through a later call.
  auto FrameReader = Reader;
  auto &FrameBlock = FrameReader.Blocks.front();
  const auto &TRI = neverd::getTargetRegInfo(Image.Arch);
  auto FrameAddress = Base;
  FrameAddress.Addr = Reader.Entry + 4;
  FrameAddress.Opcode = neverd::NdOp::INT_ADD;
  FrameAddress.Output = neverd::NdVar::tmp(0x20000, 8);
  FrameAddress.NumInputs = 2;
  FrameAddress.Inputs[0] = neverd::NdVar::reg(TRI.StackPointer, 8);
  FrameAddress.Inputs[1] = neverd::NdVar::cst(16, 8);
  neverd::LowOp Spill;
  Spill.Addr = Reader.Entry + 8;
  Spill.Opcode = neverd::NdOp::STORE;
  Spill.NumInputs = 2;
  Spill.Inputs[0] = FrameAddress.Output;
  Spill.Inputs[1] = Base.Output;
  auto StackBase = Base;
  StackBase.Addr = Reader.Entry + 12;
  StackBase.Inputs[0] = Spill.Inputs[0];
  auto FrameLoad = Read;
  FrameLoad.Addr = Reader.Entry + 16;
  FrameBlock.Ops = {Base, FrameAddress, Spill, StackBase, FrameLoad};
  FrameBlock.EndAddr = Reader.Entry + 20;
  const auto Unobserved = arbitrate({Owner, FrameReader});
  ASSERT_TRUE(Unobserved.AnalysisComplete);
  EXPECT_TRUE(Unobserved.UnsafeBranches.empty());

  auto Argument = Base;
  Argument.Addr = Reader.Entry + 20;
  Argument.Output = neverd::NdVar::reg(TRI.IntParamRegs.front(), 8);
  Argument.Inputs[0] = FrameLoad.Output;
  FrameBlock.Ops.push_back(Argument);
  neverd::LowOp Call;
  Call.Addr = Reader.Entry + 24;
  Call.Opcode = neverd::NdOp::CALL;
  Call.NumInputs = 1;
  Call.Inputs[0] = neverd::NdVar::codeAddress(Reader.Entry + 0x100, 8);
  FrameBlock.Ops.push_back(Call);
  FrameBlock.EndAddr = Reader.Entry + 28;
  const auto Escaped = arbitrate({Owner, FrameReader});
  ASSERT_TRUE(Escaped.AnalysisComplete);
  EXPECT_TRUE(Escaped.UnsafeBranches.count(Table.InsnAddr));

  // A malformed checked-load record must still use opaque effect handling.
  // Missing operands, an invalid instruction, and an invalid result width
  // cannot acquire the validated read-only contract.
  for (unsigned Mutation = 0; Mutation != 3; ++Mutation) {
    auto Malformed = Reader;
    auto &BadLoad = Malformed.Blocks.front().Ops.back();
    if (Mutation == 0)
      --BadLoad.NumInputs;
    else if (Mutation == 1)
      BadLoad.Inputs[3].Offset = 0;
    else
      BadLoad.Output.Size = 4;
    const auto Unsafe = arbitrate({Owner, Malformed});
    EXPECT_TRUE(Unsafe.AnalysisComplete) << Mutation;
    EXPECT_TRUE(Unsafe.UnsafeBranches.count(Table.InsnAddr)) << Mutation;
  }
}

static fs::path siblingCheckedA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_sibling_checked_a64.o";
}

// Checks that the dispatch whose INDIR_BR lies in [BeginName, EndName)
// publishes exactly its own retained table load and the index input of that
// load.
static void expectOwnCheckedLoadOccurrences(
    const neverd::BinaryImage &Image, const neverd::LowFunc &Low,
    const char *BeginName, const char *EndName, neverd::va_t TableBase,
    const std::vector<neverd::va_t> &Targets,
    std::set<std::pair<neverd::va_t, int>> &LoadOccurrences) {
  const neverd::Symbol *Begin = Image.findSymbol(BeginName);
  const neverd::Symbol *End = Image.findSymbol(EndName);
  ASSERT_NE(Begin, nullptr) << BeginName;
  ASSERT_NE(End, nullptr) << EndName;
  const neverd::JumpTable *JT = nullptr;
  for (const neverd::JumpTable &Candidate : Low.JumpTables)
    if (Candidate.InsnAddr >= Begin->Addr && Candidate.InsnAddr < End->Addr) {
      ASSERT_EQ(JT, nullptr) << BeginName;
      JT = &Candidate;
    }
  ASSERT_NE(JT, nullptr) << BeginName;

  EXPECT_TRUE(JT->HasBaseAddr);
  EXPECT_EQ(JT->BaseAddr, TableBase);
  EXPECT_EQ(JT->Targets, Targets) << BeginName;

  ASSERT_EQ(JT->AuthenticatedTableLoads.size(), 1u)
      << "another read of the table is not a read of this dispatch";
  const neverd::JumpTableOpOccurrence &Load =
      JT->AuthenticatedTableLoads.front();
  EXPECT_GE(Load.Addr, Begin->Addr);
  EXPECT_LT(Load.Addr, End->Addr);
  const neverd::LowOp *LoadOp =
      findExactLowOp(Low, Load.Addr, Load.Seq, neverd::NdOp::INTRINSIC);
  ASSERT_NE(LoadOp, nullptr);
  ASSERT_TRUE(neverd::originalAArch64TableLoad(*LoadOp).has_value());
  EXPECT_TRUE(LoadOccurrences.insert({Load.Addr, Load.Seq}).second);

  ASSERT_EQ(JT->SelectorUseRefs.size(), 1u)
      << "another read's index is not a selector of this dispatch";
  const neverd::JumpTableSelectorUseRef &Selector = JT->SelectorUseRefs.front();
  EXPECT_EQ(Selector.Addr, Load.Addr)
      << "the selector is the index input of the dispatch's own load";
  EXPECT_EQ(Selector.Seq, Load.Seq);
  EXPECT_EQ(Selector.ExpectedOpcode, neverd::NdOp::INTRINSIC);
  EXPECT_EQ(Selector.Role, neverd::JumpTableSelectorUseRef::ValueRole::Input);
  EXPECT_EQ(Selector.InputNo, neverd::kAddressMemoryIndexOperand + 1);
  EXPECT_EQ(Selector.ExpectedSize, neverd::kAddressMemoryNarrowIndexBytes);
}

static size_t llvmSwitchCount(const std::string &Body) {
  size_t Count = 0;
  for (std::string::size_type At = Body.find("  switch i");
       At != std::string::npos; At = Body.find("  switch i", At + 1))
    ++Count;
  return Count;
}

// The AArch64 form of
// JTE_X86_64.SiblingCandidatesPublishFromOneStageSnapshotWithOwnOccurrences.
// Every tail-duplicated dispatch reads the shared table with its own retained
// register-offset load, so the constant-base strategy recovers each branch and
// inventories the others for the consumer group.  A sibling's load is a group
// member only: each branch publishes its own load and the exact index input of
// that load.  The entry overwrites its index register before the branch and
// the target bodies load the entry over their index, so a register read at
// the branch would name the wrong value.
TEST_F(JTE_AArch64, CheckedLoadSiblingsPublishOwnOccurrences) {
  auto ImageOrErr = neverd::loadBinary(siblingCheckedA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  const neverd::Symbol *Function =
      Image.findSymbol("a64_sibling_checked_loads");
  const neverd::Symbol *Table = Image.findSymbol("a64_sibling_checked_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 4u * 8u);

  struct Sibling {
    const char *BeginName;
    const char *EndName;
  };
  const std::array<Sibling, 5> Siblings = {{
      {"a64_sibling_checked_entry_begin", "a64_sibling_checked_entry_end"},
      {"a64_sibling_checked_t0_begin", "a64_sibling_checked_t0_end"},
      {"a64_sibling_checked_t1_begin", "a64_sibling_checked_t1_end"},
      {"a64_sibling_checked_t2_begin", "a64_sibling_checked_t2_end"},
      {"a64_sibling_checked_t3_begin", "a64_sibling_checked_t3_end"},
  }};
  std::vector<neverd::va_t> Targets;
  for (size_t I = 1; I < Siblings.size(); ++I) {
    const neverd::Symbol *Target = Image.findSymbol(Siblings[I].BeginName);
    ASSERT_NE(Target, nullptr) << Siblings[I].BeginName;
    Targets.push_back(Target->Addr);
  }

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), Siblings.size())
      << "the entry and all four target bodies dispatch through the table";
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());

  std::set<std::pair<neverd::va_t, int>> LoadOccurrences;
  for (const Sibling &Expected : Siblings)
    expectOwnCheckedLoadOccurrences(Image, Low, Expected.BeginName,
                                    Expected.EndName, Table->Addr, Targets,
                                    LoadOccurrences);

  // One selector per dispatch is what lets every consumer bind it: all five
  // branches lower to a switch on the index their own load read.
  auto R = liftToLLVMIRUnopt(siblingCheckedA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_sibling_checked_loads");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(llvmSwitchCount(Body), Siblings.size()) << Body;
  EXPECT_NE(Body.find("neverd.address.load"), std::string::npos) << Body;
}

// A read of the table in a predecessor block feeds no branch.  The dispatch
// has its own same-block load, so that read is not one of its roles either.
TEST_F(JTE_AArch64, CheckedDispatchIgnoresUnrelatedTableRead) {
  auto ImageOrErr = neverd::loadBinary(siblingCheckedA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  const neverd::Symbol *Function =
      Image.findSymbol("a64_checked_load_beside_dispatch");
  const neverd::Symbol *Table = Image.findSymbol("a64_beside_dispatch_table");
  const neverd::Symbol *End = Image.findSymbol("a64_beside_dispatch_end");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_NE(End, nullptr);
  // The four two-instruction target bodies follow the dispatch in table order.
  const std::vector<neverd::va_t> Targets = {End->Addr, End->Addr + 8,
                                             End->Addr + 16, End->Addr + 24};

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  std::set<std::pair<neverd::va_t, int>> LoadOccurrences;
  expectOwnCheckedLoadOccurrences(Image, Low, "a64_beside_dispatch_begin",
                                  "a64_beside_dispatch_end", Table->Addr,
                                  Targets, LoadOccurrences);

  auto R = liftToLLVMIRUnopt(siblingCheckedA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_checked_load_beside_dispatch");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(llvmSwitchCount(Body), 1u) << Body;
  for (int Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Body;
}

TEST_F(JTE_AArch64, WSelfCopyPreservesWritableTableArgumentEscape) {
  auto Low = liftToLowIR(indexIdentityA64Obj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "a64_writable_w_self_escape");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("INDIR_BR"), std::string::npos) << LowBody;
  EXPECT_EQ(LowBody.find("INDIR_CALL"), std::string::npos) << LowBody;

  auto LLVM = liftToLLVMIRUnopt(indexIdentityA64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "a64_writable_w_self_escape");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("llvm.trap"), std::string::npos) << LLVMBody;

  auto High = liftToHighIR(indexIdentityA64Obj());
  ASSERT_EQ(High.exitCode, 0) << High.err;
  const std::string HighBody =
      lowFunctionBody(High.out, "a64_writable_w_self_escape");
  ASSERT_FALSE(HighBody.empty()) << High.out;
  EXPECT_EQ(HighBody.find("switch"), std::string::npos) << HighBody;
  EXPECT_NE(HighBody.find("goto"), std::string::npos) << HighBody;
}

TEST_F(JTE_AArch64, PageOffsetOutputRequiresExactReachingPageBase) {
  auto ImageOrErr = neverd::loadBinary(indexIdentityA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::TargetRegInfo &TRI =
      neverd::getTargetRegInfo(neverd::Arch::AArch64);
  ASSERT_FALSE(TRI.IntParamRegs.empty());
  const uint64_t X0 = TRI.IntParamRegs.front();

  auto buildFunction = [&](neverd::BinaryImage &SourceImage, const char *Name) {
    const neverd::Symbol *Sym = SourceImage.findSymbol(Name);
    EXPECT_NE(Sym, nullptr) << Name;
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::AArch64));
    neverd::CFGBuilder Builder;
    return Sym ? Builder.build(SourceImage, Decoder, Sym->Addr, Name)
               : neverd::LowFunc{};
  };
  auto outputCertificates = [&](neverd::BinaryImage &SourceImage,
                                const neverd::LowFunc &Function,
                                const char *TableName) {
    const neverd::Symbol *Table = SourceImage.findSymbol(TableName);
    EXPECT_NE(Table, nullptr) << TableName;
    std::vector<const neverd::RelocatedInstructionAddressOccurrence *> Found;
    if (!Table)
      return Found;
    for (const auto &Occurrence :
         Function.RelocatedInstructionAddressOccurrences)
      if (Occurrence.DefinesOutput && Occurrence.TargetVA == Table->Addr &&
          Occurrence.OutputWitness.isReg() &&
          Occurrence.OutputWitness.Offset == X0)
        Found.push_back(&Occurrence);
    return Found;
  };

  const neverd::LowFunc Exact =
      buildFunction(Image, "a64_writable_w_self_escape");
  const auto ExactCertificates =
      outputCertificates(Image, Exact, "a64_writable_w_self_table");
  ASSERT_EQ(ExactCertificates.size(), 1u);
  EXPECT_FALSE(ExactCertificates.front()->OutputMayDepend);

  auto WrongImageOrErr = neverd::loadBinary(pageoffWrongBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(WrongImageOrErr))
      << llvm::toString(WrongImageOrErr.takeError());
  neverd::BinaryImage &WrongImage = *WrongImageOrErr;
  const neverd::LowFunc Wrong =
      buildFunction(WrongImage, "a64_pageoff_wrong_base_no_escape");
  EXPECT_TRUE(
      outputCertificates(WrongImage, Wrong, "a64_pageoff_wrong_base_table")
          .empty())
      << "a PAGEOFF relocation alone must not authenticate its output";

  const neverd::LowFunc Clobbered =
      buildFunction(Image, "a64_pageoff_clobbered_base_no_escape");
  EXPECT_TRUE(
      outputCertificates(Image, Clobbered, "a64_pageoff_clobbered_base_table")
          .empty())
      << "a matching ADRP killed before the ADD is not a reaching source";

  auto BypassImageOrErr = neverd::loadBinary(pageoffReachingA64Obj());
  ASSERT_TRUE(static_cast<bool>(BypassImageOrErr))
      << llvm::toString(BypassImageOrErr.takeError());
  neverd::BinaryImage &BypassImage = *BypassImageOrErr;
  const neverd::Symbol *BypassFunction =
      BypassImage.findSymbol("a64_pageoff_bypass_may_escape");
  const neverd::Symbol *BypassTable =
      BypassImage.findSymbol("a64_pageoff_bypass_table");
  ASSERT_NE(BypassFunction, nullptr);
  ASSERT_NE(BypassTable, nullptr);
  neverd::Decoder BypassDecoder;
  ASSERT_TRUE(BypassDecoder.init(neverd::Arch::AArch64));
  neverd::CFGBuilder BypassBuilder;
  const neverd::LowFunc Bypass =
      BypassBuilder.build(BypassImage, BypassDecoder, BypassFunction->Addr,
                          "a64_pageoff_bypass_may_escape");
  std::vector<const neverd::RelocatedInstructionAddressOccurrence *>
      BypassCertificates;
  for (const auto &Occurrence : Bypass.RelocatedInstructionAddressOccurrences)
    if (Occurrence.DefinesOutput && Occurrence.TargetVA == BypassTable->Addr &&
        Occurrence.OutputWitness.isReg() &&
        Occurrence.OutputWitness.Offset == X0)
      BypassCertificates.push_back(&Occurrence);
  ASSERT_EQ(BypassCertificates.size(), 1u);
  EXPECT_TRUE(BypassCertificates.front()->OutputMayDepend)
      << "the direct predecessor prevents an exact output certificate, but "
         "the ADRP path remains a conservative escape source";
}

TEST_F(JTE_AArch64, WrongBasePageOffsetFailsClosedOnEscape) {
  auto ImageOrErr = neverd::loadBinary(pageoffWrongBaseA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_pageoff_wrong_base_no_escape");
  ASSERT_NE(Function, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr,
                                            "a64_pageoff_wrong_base_no_escape");
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 2u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());

  // The escaping stale address refuses the function, and the lifted module
  // leaves it out with the reason at its head.
  auto LLVM = liftToLLVMIRUnopt(pageoffWrongBaseA64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string Note =
      notLiftedNote(LLVM.out, "a64_pageoff_wrong_base_no_escape");
  EXPECT_NE(Note.find("incomplete relocatable address value"),
            std::string::npos)
      << LLVM.out;
  EXPECT_NE(Note.find("escapes through a call argument"), std::string::npos)
      << LLVM.out;
  EXPECT_FALSE(
      definesLLVMFunction(LLVM.out, "a64_pageoff_wrong_base_no_escape"))
      << LLVM.out;
}

TEST_F(JTE_AArch64, ClobberedPageOffsetKeepsIndependentSwitch) {
  auto LLVM = liftToLLVMIRUnopt(indexIdentityA64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string Body =
      llvmFunctionBody(LLVM.out, "a64_pageoff_clobbered_base_no_escape");
  ASSERT_FALSE(Body.empty()) << LLVM.out;
  EXPECT_NE(Body.find("switch i"), std::string::npos) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 0)) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 1)) << Body;
}

TEST_F(JTE_AArch64, BypassedPageBaseMayEscapeWritableTable) {
  auto Low = liftToLowIR(pageoffReachingA64Obj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string LowBody =
      lowFunctionBody(Low.out, "a64_pageoff_bypass_may_escape");
  ASSERT_FALSE(LowBody.empty()) << Low.out;
  EXPECT_NE(LowBody.find("INDIR_BR"), std::string::npos) << LowBody;
  EXPECT_EQ(LowBody.find("INDIR_CALL"), std::string::npos) << LowBody;

  // An all-path-inexact relocated address must not reach a static switch:
  // the lifted module leaves the function out.
  auto LLVM = liftToLLVMIRUnopt(pageoffReachingA64Obj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_NE(notLiftedNote(LLVM.out, "a64_pageoff_bypass_may_escape")
                .find("incomplete relocatable address value"),
            std::string::npos)
      << LLVM.out;
  EXPECT_FALSE(definesLLVMFunction(LLVM.out, "a64_pageoff_bypass_may_escape"))
      << LLVM.out;
}

TEST_F(JTE_AArch64, PageOffsetPairsAcrossOwnersOnTheSamePage) {
  auto ImageOrErr = neverd::loadBinary(pageoffAlternativesA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("a64_pageoff_same_page_cross_owner");
  const neverd::Symbol *TargetA = Image.findSymbol("a64_pageoff_same_page_a");
  const neverd::Symbol *PageSourceB =
      Image.findSymbol("a64_pageoff_same_page_b");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(TargetA, nullptr);
  ASSERT_NE(PageSourceB, nullptr);
  const neverd::Section *OwnerA = Image.getSectionFor(TargetA->Addr);
  const neverd::Section *OwnerB = Image.getSectionFor(PageSourceB->Addr);
  ASSERT_NE(OwnerA, nullptr);
  ASSERT_NE(OwnerB, nullptr);
  EXPECT_NE(OwnerA->VA, OwnerB->VA);
  EXPECT_EQ(TargetA->Addr & ~neverd::va_t{0xfff},
            PageSourceB->Addr & ~neverd::va_t{0xfff});

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::AArch64));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(
      Image, Decoder, Function->Addr, "a64_pageoff_same_page_cross_owner");
  const neverd::TargetRegInfo &TRI =
      neverd::getTargetRegInfo(neverd::Arch::AArch64);
  ASSERT_FALSE(TRI.IntParamRegs.empty());
  std::vector<const neverd::RelocatedInstructionAddressOccurrence *> Found;
  for (const auto &Occurrence : Low.RelocatedInstructionAddressOccurrences)
    if (Occurrence.DefinesOutput && Occurrence.TargetVA == TargetA->Addr &&
        Occurrence.OutputWitness.isReg() &&
        Occurrence.OutputWitness.Offset == TRI.IntParamRegs.front())
      Found.push_back(&Occurrence);
  ASSERT_EQ(Found.size(), 1u);
  EXPECT_FALSE(Found.front()->OutputMayDepend)
      << "same-page arithmetic is exact even when the authenticated ADRP and "
         "PAGEOFF symbols have different container owners";
  EXPECT_EQ(Found.front()->TargetOwnerVA, OwnerA->VA);
}

TEST_F(JTE_AArch64,
       DifferentPageAlternativesDoNotLoseEitherWritableTableEscape) {
  auto ImageOrErr = neverd::loadBinary(pageoffAlternativesA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Escape =
      Image.findSymbol("a64_pageoff_two_page_escape");
  const neverd::Symbol *TableA =
      Image.findSymbol("a64_pageoff_two_page_table_a");
  const neverd::Symbol *TableB =
      Image.findSymbol("a64_pageoff_two_page_table_b");
  ASSERT_NE(Escape, nullptr);
  ASSERT_NE(TableA, nullptr);
  ASSERT_NE(TableB, nullptr);
  EXPECT_EQ(TableA->Addr & neverd::va_t{0xfff},
            TableB->Addr & neverd::va_t{0xfff});
  EXPECT_NE(TableA->Addr & ~neverd::va_t{0xfff},
            TableB->Addr & ~neverd::va_t{0xfff});

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::AArch64));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc EscapeLow = Builder.build(
      Image, Decoder, Escape->Addr, "a64_pageoff_two_page_escape");
  std::vector<const neverd::RelocatedInstructionAddressOccurrence *> Found;
  for (const auto &Occurrence :
       EscapeLow.RelocatedInstructionAddressOccurrences)
    if (Occurrence.DefinesOutput && Occurrence.TargetVA == TableA->Addr)
      Found.push_back(&Occurrence);
  ASSERT_EQ(Found.size(), 1u);
  EXPECT_TRUE(Found.front()->OutputMayDepend)
      << "the PAGEOFF relocation names A, but the B-page predecessor remains "
         "a feasible output alternative";

  llvm::LLVMContext Context;
  neverd::PipelineOptions Options;
  Options.DumpLow = true;
  Options.EmitDumpOutput = false;
  neverd::Pipeline Pipeline;
  neverd::PipelineResult Result = Pipeline.run(Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  auto findLow = [&](const char *Name) -> const neverd::LowFunc * {
    auto It = std::find_if(
        Result.LowFuncs.begin(), Result.LowFuncs.end(),
        [&](const neverd::LowFunc &Function) { return Function.Name == Name; });
    return It == Result.LowFuncs.end() ? nullptr : &*It;
  };
  for (const char *Name :
       {"a64_pageoff_two_page_dispatch_a", "a64_pageoff_two_page_dispatch_b"}) {
    const neverd::LowFunc *Function = findLow(Name);
    ASSERT_NE(Function, nullptr) << Name;
    ASSERT_FALSE(Function->JumpTables.empty()) << Name;
    EXPECT_TRUE(std::all_of(
        Function->JumpTables.begin(), Function->JumpTables.end(),
        [](const neverd::JumpTable &JT) { return JT.MutatedUnsafe; }))
        << Name
        << " must fail closed when a partial output witness makes "
           "module escape analysis incomplete";
    for (const neverd::JumpTable &JT : Function->JumpTables)
      EXPECT_TRUE(Function->UnsafeIndirectBranchAddresses.count(JT.InsnAddr))
          << Name;
  }
}

TEST_F(JTE_AArch64, NonNominalReachingPageStillEscapesTheWritableTable) {
  auto ImageOrErr = neverd::loadBinary(pageoffNominalMissA64Obj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *TableA =
      Image.findSymbol("a64_pageoff_nominal_miss_table_a");
  const neverd::Symbol *TableB =
      Image.findSymbol("a64_pageoff_nominal_miss_table_b");
  ASSERT_NE(TableA, nullptr);
  ASSERT_NE(TableB, nullptr);
  EXPECT_EQ(TableA->Addr & neverd::va_t{0xfff},
            TableB->Addr & neverd::va_t{0xfff});
  EXPECT_NE(TableA->Addr & ~neverd::va_t{0xfff},
            TableB->Addr & ~neverd::va_t{0xfff});

  llvm::LLVMContext Context;
  neverd::PipelineOptions Options;
  Options.DumpLow = true;
  Options.EmitDumpOutput = false;
  neverd::Pipeline Pipeline;
  neverd::PipelineResult Result = Pipeline.run(Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  auto It = std::find_if(Result.LowFuncs.begin(), Result.LowFuncs.end(),
                         [](const neverd::LowFunc &Function) {
                           return Function.Name ==
                                  "a64_pageoff_nominal_miss_dispatch_b";
                         });
  ASSERT_NE(It, Result.LowFuncs.end());
  ASSERT_FALSE(It->JumpTables.empty());
  EXPECT_TRUE(
      std::all_of(It->JumpTables.begin(), It->JumpTables.end(),
                  [](const neverd::JumpTable &JT) { return JT.MutatedUnsafe; }))
      << "the only reaching ADRP page is B, so passing the PAGEOFF result to "
         "an opaque callee must invalidate B's writable static table";
  for (const neverd::JumpTable &JT : It->JumpTables)
    EXPECT_TRUE(It->UnsafeIndirectBranchAddresses.count(JT.InsnAddr));
}

// A W0 guard must not bound the unmodified X0 table index, so the dispatch
// stays the explicit failure of an unresolved indirect branch: no switch over
// the table's entries, and no tail call through an address computed within
// the function (IndirectTailFrame).
TEST_F(JTE_AArch64, CompactIndexRejectsWGuardForUnmodifiedXValue) {
  auto R = liftToLLVMIRUnopt(widthMismatchA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_compact_w_guard_x_index");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
}

static fs::path denseMaskA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_dense_mask_a64.o";
}

// `ubfx w9, w24, #1, #2` then `ldrh [xBase, x9, lsl #1]` has no compare of
// that lane. The two-bit mask is the domain. Guards on other registers, and
// the halfword past the four slots, do not change it.
TEST_F(JTE_AArch64, UbfxDenseMaskPublishesTheHalfwordTable) {
  auto R = liftToLLVMIRUnopt(denseMaskA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_ubfx_dense_half");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case : {0, 1, 2, 3})
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
  expectSwitchNotOnLoadedEntry(Body, "i16");
}

// A compare of the masked lane is tighter than the mask. The mask must not
// publish the slots the compare excludes.
TEST_F(JTE_AArch64, UbfxDenseMaskDoesNotReplaceATighterCompare) {
  auto R = liftToLLVMIRUnopt(denseMaskA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_ubfx_dense_half_tighter");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 0)) << Body;
  EXPECT_TRUE(llvmHasSwitchCase(Body, 1)) << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 2)) << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 3)) << Body;
  EXPECT_EQ(Body.find("ret i64 498"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// A write or a call after the mask replaces the lane. The old mask is not
// the index.
TEST_F(JTE_AArch64, UbfxDenseMaskRejectsALaterClobberOrCall) {
  auto R = liftToLLVMIRUnopt(denseMaskA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  for (const char *Name :
       {"a64_ubfx_dense_half_clobber", "a64_ubfx_dense_half_call"}) {
    const std::string Body = llvmFunctionBody(R.out, Name);
    ASSERT_FALSE(Body.empty()) << Name << "\n" << R.out;
    EXPECT_EQ(Body.find("switch"), std::string::npos) << Name << "\n" << Body;
    EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Name << "\n"
                                                          << Body;
  }
}

static fs::path laneIdentityA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_lane_identity_a64.o";
}

// Eighty copies sit past the guard depth. The compare of the subtracted lane
// is the domain; the copies are not. The word after the four proved slots
// stays out.
TEST_F(JTE_AArch64, DeepLaneComparePublishesTheSubIndex) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_deep_w_sub_x_index");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `and x8, x24, #0xffffffff` is the compared W lane. A long copy chain of
// w24 does not have to be walked. The slot past `cmp #4` stays out.
TEST_F(JTE_AArch64, DeepLaneComparePublishesTheFullLaneAnd) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_deep_full_lane_and");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 5; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 5)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `cmp x9` does not read the subtracted w8 that indexes the table.
TEST_F(JTE_AArch64, LaneCompareRejectsADifferentRegister) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_lane_compare_other_reg");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// A write of the index after the compare replaces the compared lane.
TEST_F(JTE_AArch64, LaneCompareRejectsALaterClobber) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_lane_compare_clobber");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Other controlling branches compare the incoming argument. That value-query
// session is not the compare of the subtracted lane. The slot past `cmp #3`
// stays out.
TEST_F(JTE_AArch64, GuardBudgetKeepsWordCompareAmongBranches) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_guard_budget_keeps_word_compare");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Add chains ahead of the compare exhaust the guard-syntax account while
// they are materialized. That unfinished work is not the compare. The slot
// past `cmp #3` stays out.
TEST_F(JTE_AArch64, GuardBudgetKeepsTheLaneCompare) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_guard_budget_keeps_lane_compare");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Fifty adds leave too little of the syntax account to build the compare.
// Walking that compare again on the ordinary account publishes it. The slot
// past `cmp #3` stays out.
TEST_F(JTE_AArch64, GuardBudgetRetriesTheLaneCompare) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_guard_budget_retries_lane_compare");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Selects and controlling branches exhaust the alias allowance before the
// compare. The unfinished scan is not the compare, and the copies of the
// lane are not the domain. The slot past `cmp #3` stays out.
TEST_F(JTE_AArch64, AliasBudgetKeepsTheLaneCompare) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_alias_budget_keeps_lane_compare");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `(ldrh >> 12) ^ 8` is 0..15. `cmp #0xf; b.eq` drops 15. The following
// word is not an entry.
TEST_F(JTE_AArch64, HalfShiftXorExcludesTheTop) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_half_shift_xor_excludes_top");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 15; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 15)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// The same shift and XOR with `b.hi` keeps all sixteen values. The word
// after the prefix is not an entry.
TEST_F(JTE_AArch64, HalfShiftXorKeepsThePrefix) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_half_shift_xor_keeps_prefix");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 16; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 16)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `cmp #0xf; b.eq` on an unbounded register is a hole, not a prefix.
TEST_F(JTE_AArch64, EqualityWithoutPrefixStaysUnresolved) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_eq_without_prefix");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// An AND before the shift is not the full-width certificate.
TEST_F(JTE_AArch64, MaskBeforeShiftStaysUnresolved) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_mask_before_shift_excludes_top");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Both ANDs recompute `x0 & 0xff`. `cmp #3` publishes four slots. The byte
// mask is not a full-lane AND. The following word stays out.
TEST_F(JTE_AArch64, SameSourceByteAndPublishesTheCompare) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_same_source_byte_and");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// A write of the shared source between the two ANDs replaces the lane.
TEST_F(JTE_AArch64, SameSourceByteAndRejectsASourceClobber) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_same_source_byte_and_clobber");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `#0xf` does not repeat the compared `#0xff` lane.
TEST_F(JTE_AArch64, SameSourceByteAndRejectsADifferentMask) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_same_source_byte_and_mismatch");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `(n ^ 7) & 0xf == 0` removes index 15 of `(n ^ 8) & 0xf`. The raw sixteen
// slots would include the poison word.
TEST_F(JTE_AArch64, CorrelatedMaskExcludesTheTop) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_correlated_mask_excludes_top");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 15; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 15)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Excluding index 9 leaves a hole. The mask must not publish 0..15.
TEST_F(JTE_AArch64, CorrelatedMaskRejectsAnInteriorHole) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_correlated_mask_interior");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `cmp w9, #100` names a register that `and x9, x0, #7` replaces. The mask
// publishes eight slots. The following word stays out.
TEST_F(JTE_AArch64, DeadRegisterAndMaskPublishesEight) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_dead_reg_and_mask");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 8; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 8)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// The compare after the mask is the live index. The raw mask of eight must
// not publish the poison word.
TEST_F(JTE_AArch64, CompareAfterAndStaysTighter) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_and_then_tighter_compare");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `cmp w10` reads the low lane of an X reload whose slot was stored from the
// lifter's zero-extend. The four proved slots publish.
TEST_F(JTE_AArch64, ZeroExtendedSpillComparePublishes) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_w_compare_x_spill");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// An X move stored and reloaded is not a zero-extended W lane.
TEST_F(JTE_AArch64, PlainXSpillStaysUnresolved) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_x_spill_without_zext");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Two reloads of one slot are the W compare when the store zero-extends a
// W write. A call before the compare and a later write of the compared
// register do not replace the index reload. Index 4 stays out.
TEST_F(JTE_AArch64, SameSlotZeroExtendReloadPublishes) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_same_slot_zext_reload");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Two reloads of a plain X store are not the W compare.
TEST_F(JTE_AArch64, SameSlotPlainXReloadStaysUnresolved) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_same_slot_plain_x");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// A later plain X store of the same slot replaces the zero-extended lane.
TEST_F(JTE_AArch64, SameSlotZeroExtendClobberStaysUnresolved) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_same_slot_zext_clobber");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// The byte-table index is a zero-extended copy of the compared slot.
TEST_F(JTE_AArch64, CopiedSlotPublishesTheCompare) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_copied_slot_byte_table");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 3; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 3)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// paciasp signs the link with SP. The shadow store of that link does not
// publish the spilled index, so a case call that branches back still
// publishes the compare. The next byte stays out.
TEST_F(JTE_AArch64, CopiedSlotPacRoundTripPublishesTheCompare) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_copied_slot_pac_roundtrip");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 3; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 3)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// Passing SP on the case path that branches back publishes the frame.
TEST_F(JTE_AArch64, CopiedSlotPacRoundTripRejectsAFrameArgument) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_copied_slot_pac_passes_sp");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// A later store to the compared slot is a different value.
TEST_F(JTE_AArch64, CopiedSlotRejectsALaterStore) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_copied_slot_clobber");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// mov w8, w0 before the compare survives adrp x0. cmp #3 publishes four
// slots. The following byte stays out.
TEST_F(JTE_AArch64, CopiedRegisterPublishesTheCompare) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_copied_register_byte_table");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// A later write of the copied register replaces the lane.
TEST_F(JTE_AArch64, CopiedRegisterRejectsALaterClobber) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_copied_register_clobber");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// The copy has to be from the compared register.
TEST_F(JTE_AArch64, CopiedRegisterRejectsADifferentSource) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body = llvmFunctionBody(R.out, "a64_copied_register_other");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// A write of the compared register between the copy and the compare is a
// different value.
TEST_F(JTE_AArch64, CopiedRegisterRejectsASourceWrite) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_copied_register_source_clobber");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// The b.hi target is a bti j; ret after the next function's paciasp. The
// in-range slot that names it is that edge. cmp #3 publishes 0..3. The
// following byte is not a case.
TEST_F(JTE_AArch64, SharedTailPublishesTheDecodedEdge) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_shared_tail_byte_table");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 4; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 4)) << Body;
  EXPECT_NE(Body.find("ret i64 140"), std::string::npos) << Body;
  EXPECT_NE(Body.find("ret i64 141"), std::string::npos) << Body;
  EXPECT_NE(Body.find("ret i64 143"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// An in-range slot names an interior of the next function that no direct
// edge decoded. The table stays unresolved.
TEST_F(JTE_AArch64, SharedTailRejectsAnUndecodedForeignInterior) {
  auto R = liftToLLVMIRUnopt(laneIdentityA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_foreign_slot_byte_table");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_EQ(Body.find("switch"), std::string::npos) << Body;
  EXPECT_NE(Body.find("@llvm.trap"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

// `cmp w0, #100` does not read `w0 & 7`. The mask, not the compare, is the
// domain, so the halfwords after the eight proved slots stay out.
TEST_F(JTE_AArch64, DenseAndClampsAWiderCompareOfAnotherRegister) {
  auto R = liftToLLVMIRUnopt(denseMaskA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Body =
      llvmFunctionBody(R.out, "a64_and_clamps_wide_compare");
  ASSERT_FALSE(Body.empty()) << R.out;
  for (uint64_t Case = 0; Case < 8; ++Case)
    EXPECT_TRUE(llvmHasSwitchCase(Body, Case)) << Case << "\n" << Body;
  EXPECT_FALSE(llvmHasSwitchCase(Body, 8)) << Body;
  EXPECT_EQ(Body.find("ret i64 499"), std::string::npos) << Body;
}

static fs::path worldClassA64Obj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_worldclass_a64.o";
}

TEST_F(JTE_AArch64, WorldClassAllStagesSucceed) {
  verifyAllStages(worldClassA64Obj());
}

TEST_F(JTE_AArch64, WorldClassNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(worldClassA64Obj());
}

TEST_F(JTE_AArch64, WorldClassRecoversSwitches) {
  auto R = liftToLLVMIR(worldClassA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  size_t Switches = 0;
  for (std::string::size_type P = R.out.find("switch i", 0);
       P != std::string::npos; P = R.out.find("switch i", P + 1))
    ++Switches;
  EXPECT_GE(Switches, 3u)
      << "Expected the adversarial tables to recover as switches:\n"
      << R.out;
}

// AArch64 -O1 lowers the gapped signed switch to a comparison tree rather than
// one indexed table, so the negative case value surfaces in the recovered
// switch/branch conditions rather than as a single `case -4:` arm.  Requiring
// the signed value -4 to appear in the LLVM IR proves the negative label was
// recovered with correct sign regardless of the structurer's rendering.
TEST_F(JTE_AArch64, WorldClassSignedNegativeLabels) {
  auto R = liftToLLVMIR(worldClassA64Obj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(R.contains("i32 -4") || R.contains(", -4") || R.contains("-4,"))
      << "Expected the signed value -4 from wc_signed_gap to be recovered:\n"
      << R.out;
}

//===----------------------------------------------------------------------===//
// ARM32
//===----------------------------------------------------------------------===//

class JTE_ARM32 : public NeverDLiftTest {};

TEST_F(JTE_ARM32, InlineStateDomainKeepsConditionalResetAndExitPredicates) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_inline_state_domain_arm.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  const auto *Entry = Image.findSymbol("arm_inline_state_domain");
  ASSERT_NE(Entry, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const auto Low = Builder.build(Image, Decoder, Entry->Addr, Entry->Name);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 2u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
}

TEST_F(JTE_ARM32, InlineStateDomainRejectsUnrelatedPredicateAndZeroBackedge) {
  auto ImageOrErr = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                       "test_inline_state_domain_arm.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const auto &Image = *ImageOrErr;
  for (const char *Name : {"arm_inline_state_other_condition",
                           "arm_inline_state_wrong_sentinel"}) {
    SCOPED_TRACE(Name);
    const auto *Entry = Image.findSymbol(Name);
    ASSERT_NE(Entry, nullptr);
    neverd::Decoder Decoder;
    ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(Image, Decoder, Entry->Addr, Entry->Name);
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
    EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  }
}

TEST_F(JTE_ARM32, NormalizedMergedStatesRequireEveryArmInRange) {
  auto Image = neverd::loadBinary(fs::path(TEST_OBJ_DIR) /
                                  "test_inline_state_domain_arm.o");
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image->Arch, Image->Mode));
  for (const char *Name :
       {"arm_inline_merged_states", "arm_inline_merged_outside"}) {
    SCOPED_TRACE(Name);
    const auto *Entry = Image->findSymbol(Name);
    ASSERT_NE(Entry, nullptr);
    neverd::CFGBuilder Builder;
    const auto Low = Builder.build(*Image, Decoder, Entry->Addr, Entry->Name);
    if (Entry->Name == "arm_inline_merged_states") {
      ASSERT_EQ(Low.JumpTables.size(), 1u);
      EXPECT_EQ(Low.JumpTables.front().Targets.size(), 4u);
      EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    } else {
      EXPECT_TRUE(Low.JumpTables.empty());
      EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
    }
  }
}

static fs::path jteARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_enhanced_arm.o";
}

static fs::path indexIdentityARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_index_identity_arm.obj";
}

static fs::path incompleteDomainARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_incomplete_domain_arm.obj";
}

static fs::path tableBranchELFARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_tbb_elf_arm.o";
}

static fs::path predicatedModuleEscapeARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_module_predicated_escape_arm.o";
}

static fs::path rel32ReachingARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_arm_rel32_reaching.o";
}

static fs::path rel32MultipleSourcesARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_arm_rel32_multiple_sources.o";
}

TEST_F(JTE_ARM32, AllStagesSucceed) { verifyAllStages(jteARMObj()); }

TEST_F(JTE_ARM32, LowIRHasBranchOrIndirect) {
  auto R = liftToLowIR(jteARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  EXPECT_TRUE(R.contains("INDIR_BR") || R.contains("COND_BR"))
      << "Expected INDIR_BR or COND_BR in ARM32 LowIR";
}

TEST_F(JTE_ARM32, HighIRHasControlFlow) {
  auto R = liftToHighIR(jteARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  bool HasControl = R.out.find("switch") != std::string::npos ||
                    R.out.find("case ") != std::string::npos ||
                    R.out.find("if") != std::string::npos ||
                    R.out.find("return") != std::string::npos;
  EXPECT_TRUE(HasControl) << "Expected control flow in HighIR";
}

TEST_F(JTE_ARM32, LLVMIRNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(jteARMObj());
}

TEST_F(JTE_ARM32, DecompileSucceeds) {
  auto R = decompileToHighC(jteARMObj());
  ASSERT_EQ(R.exitCode, 0) << "Decompile failed: " << R.err;
  auto CFile = tmpFile("decompiled_high.c");
  ASSERT_TRUE(fs::exists(CFile));
}

TEST_F(JTE_ARM32, TBBInclusiveGuardKeepsLastCaseWithoutPoison) {
  auto R = liftToLLVMIRUnopt(indexIdentityARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = llvmFunctionBody(R.out, "arm_tbb_inclusive");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("i32 0, label"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 1, label"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 2, label"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i32 399"), std::string::npos) << Body;
}

TEST_F(JTE_ARM32, TBHExclusiveGuardRejectsAdjacentPoison) {
  auto R = liftToLLVMIRUnopt(indexIdentityARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = llvmFunctionBody(R.out, "arm_tbh_exclusive");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("i32 0, label"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 1, label"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("i32 2, label"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i32 499"), std::string::npos) << Body;
}

TEST_F(JTE_ARM32, TBBInclusiveGuardFollowsExactFrameSpillReload) {
  auto R = liftToLLVMIRUnopt(indexIdentityARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = llvmFunctionBody(R.out, "arm_tbb_spill_inclusive");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("i32 0, label"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 1, label"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 2, label"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("ret i32 599"), std::string::npos) << Body;
  expectSwitchNotOnLoadedEntry(Body, "i8");
}

// An ELF `$d` mapping symbol marks the table after TBB/TBH as data. That
// table is the instruction's PC, and it still bases every target.
TEST_F(JTE_ARM32, ELFTableBranchTargetsTakeTheirBaseFromADataTable) {
  auto R = liftToLLVMIRUnopt(tableBranchELFARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const std::string Byte = llvmFunctionBody(R.out, "elf_tbb_copied_index");
  ASSERT_FALSE(Byte.empty()) << R.out;
  for (const char *Case :
       {"i32 0, label", "i32 1, label", "i32 2, label", "i32 3, label"})
    EXPECT_NE(Byte.find(Case), std::string::npos) << Case << "\n" << Byte;
  const std::string Half = llvmFunctionBody(R.out, "elf_tbh_index");
  ASSERT_FALSE(Half.empty()) << R.out;
  EXPECT_NE(Half.find("i32 0, label"), std::string::npos) << Half;
  EXPECT_NE(Half.find("i32 1, label"), std::string::npos) << Half;
  EXPECT_EQ(Half.find("i32 2, label"), std::string::npos) << Half;
}

TEST_F(JTE_ARM32, ELFTableBranchRejectsTargetInMappedData) {
  auto Image = neverd::loadBinary(tableBranchELFARMObj());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  const auto *Entry = Image->findSymbol("elf_tbb_data_target");
  ASSERT_NE(Entry, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(*Image));
  neverd::CFGBuilder Builder;
  const auto Low = Builder.build(*Image, Decoder, Entry->Addr, Entry->Name);
  EXPECT_TRUE(Low.JumpTables.empty());
  EXPECT_TRUE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_BR));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  auto R = liftToLowIR(tableBranchELFARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const auto Body = lowFunctionBody(R.out, "elf_tbb_data_target");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  for (const char *Name : {"elf_bx_tail", "elf_mov_pc_tail"}) {
    const auto Tail = lowFunctionBody(R.out, Name);
    ASSERT_FALSE(Tail.empty()) << Name << "\n" << R.out;
    EXPECT_NE(Tail.find("INDIR_CALL"), std::string::npos) << Name << "\n"
                                                          << Tail;
    EXPECT_NE(Tail.find("RETURN"), std::string::npos) << Name << "\n" << Tail;
  }
}

TEST_F(JTE_ARM32, PredicatedMaskDoesNotNarrowTheUntakenPath) {
  auto R = liftToLowIR(incompleteDomainARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "arm_tbb_predicated_mask");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x8FC:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x8FD:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x8FE:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x8FF:4"), std::string::npos) << Body;
}

TEST_F(JTE_ARM32, PredicatedMaskOffsetDoesNotCreateACompleteDomain) {
  auto R = liftToLowIR(incompleteDomainARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "arm_tbb_predicated_offset");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x906:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x907:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x908:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x95F:4"), std::string::npos) << Body;
}

TEST_F(JTE_ARM32, PredicatedMaskTaintSurvivesLowByteExtraction) {
  auto R = liftToLowIR(incompleteDomainARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  std::string Body = lowFunctionBody(R.out, "arm_tbb_predicated_mask_low8");
  ASSERT_FALSE(Body.empty()) << R.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x910:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x911:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x912:4"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("cst:0x95E:4"), std::string::npos) << Body;
}

TEST_F(JTE_ARM32, PredicatedLoadPreservesSkippedTableArgumentEscape) {
  auto Low = liftToLowIR(predicatedModuleEscapeARMObj());
  ASSERT_EQ(Low.exitCode, 0) << Low.err;
  const std::string Body =
      lowFunctionBody(Low.out, "arm_predicated_load_may_escape_table");
  ASSERT_FALSE(Body.empty()) << Low.out;
  EXPECT_NE(Body.find("INDIR_BR"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("INDIR_CALL"), std::string::npos) << Body;

  auto LLVM = liftToLLVMIRUnopt(predicatedModuleEscapeARMObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string LLVMBody =
      llvmFunctionBody(LLVM.out, "arm_predicated_load_may_escape_table");
  ASSERT_FALSE(LLVMBody.empty()) << LLVM.out;
  EXPECT_EQ(LLVMBody.find("switch i"), std::string::npos) << LLVMBody;
  EXPECT_NE(LLVMBody.find("llvm.trap"), std::string::npos) << LLVMBody;
}

TEST_F(JTE_ARM32, PredicatedUnrelatedLoadDoesNotRejectStaticTable) {
  auto LLVM = liftToLLVMIRUnopt(predicatedModuleEscapeARMObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string Body =
      llvmFunctionBody(LLVM.out, "arm_predicated_unrelated_load_keeps_table");
  ASSERT_FALSE(Body.empty()) << LLVM.out;
  EXPECT_NE(Body.find("switch i"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 0, label"), std::string::npos) << Body;
  EXPECT_NE(Body.find("i32 1, label"), std::string::npos) << Body;
}

TEST_F(JTE_ARM32, RelativeLiteralOutputRequiresExactReachingLoad) {
  auto ExactImageOrErr = neverd::loadBinary(predicatedModuleEscapeARMObj());
  ASSERT_TRUE(static_cast<bool>(ExactImageOrErr))
      << llvm::toString(ExactImageOrErr.takeError());
  neverd::BinaryImage &ExactImage = *ExactImageOrErr;
  const neverd::Symbol *ExactFunction =
      ExactImage.findSymbol("arm_predicated_load_may_escape_table");
  const neverd::Symbol *ExactTarget =
      ExactImage.findSymbol("arm_predicated_escape_table");
  ASSERT_NE(ExactFunction, nullptr);
  ASSERT_NE(ExactTarget, nullptr);
  neverd::Decoder ExactDecoder;
  ASSERT_TRUE(ExactDecoder.init(neverd::Arch::ARM));
  neverd::CFGBuilder ExactBuilder;
  const neverd::LowFunc Exact =
      ExactBuilder.build(ExactImage, ExactDecoder, ExactFunction->Addr,
                         "arm_predicated_load_may_escape_table");
  const neverd::TargetRegInfo &TRI =
      neverd::getTargetRegInfo(neverd::Arch::ARM);
  ASSERT_FALSE(TRI.IntParamRegs.empty());
  std::vector<const neverd::RelocatedInstructionAddressOccurrence *>
      ExactCertificates;
  for (const auto &Occurrence : Exact.RelocatedInstructionAddressOccurrences)
    if (Occurrence.DefinesOutput && Occurrence.TargetVA == ExactTarget->Addr &&
        Occurrence.OutputWitness.isReg() &&
        Occurrence.OutputWitness.Offset == TRI.IntParamRegs.front())
      ExactCertificates.push_back(&Occurrence);
  ASSERT_EQ(ExactCertificates.size(), 1u);
  EXPECT_FALSE(ExactCertificates.front()->OutputMayDepend)
      << "the exact literal LOAD must authenticate the argument-producing "
         "PC ADD";

  auto ImageOrErr = neverd::loadBinary(rel32ReachingARMObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("arm_rel32_bypass_may_depend");
  const neverd::Symbol *Target = Image.findSymbol("arm_rel32_bypass_target");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Target, nullptr);
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::ARM));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr,
                                            "arm_rel32_bypass_may_depend");
  std::vector<const neverd::RelocatedInstructionAddressOccurrence *> Found;
  for (const auto &Occurrence : Low.RelocatedInstructionAddressOccurrences)
    if (Occurrence.DefinesOutput && Occurrence.TargetVA == Target->Addr)
      Found.push_back(&Occurrence);
  ASSERT_EQ(Found.size(), 1u);
  EXPECT_TRUE(Found.front()->OutputMayDepend)
      << "the direct predecessor must prevent an exact output certificate";
}

TEST_F(JTE_ARM32, ExactRelativeLiteralOutputSurvivesMedLowering) {
  auto ImageOrErr = neverd::loadBinary(rel32ReachingARMObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(neverd::Arch::ARM));

  for (const char *Name :
       {"arm_rel32_same_offset_a", "arm_rel32_same_target_two_literals",
        "arm_rel32_bypass_may_depend"}) {
    SCOPED_TRACE(Name);
    const neverd::Symbol *Function = Image.findSymbol(Name);
    ASSERT_NE(Function, nullptr);
    neverd::CFGBuilder Builder;
    const neverd::LowFunc Low =
        Builder.build(Image, Decoder, Function->Addr, Name);
    neverd::LowToMedConverter Converter;
    Converter.setBinaryImage(&Image);
    const neverd::MedFunc Med =
        Converter.convert(Low, neverd::Arch::ARM, neverd::BinaryFormat::ELF);

    size_t Certificates = 0;
    for (const auto &Occurrence : Low.RelocatedInstructionAddressOccurrences) {
      if (!Occurrence.DefinesOutput ||
          Occurrence.OutputOpcode != neverd::NdOp::INT_ADD)
        continue;
      ++Certificates;
      const neverd::MedOp *Bound = nullptr;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Addr == Occurrence.InstructionAddr &&
              Op.OriginSeq == Occurrence.OpSeq &&
              Op.Output.Kind == neverd::MedVar::Reg &&
              Op.Output.RegOff == Occurrence.OutputWitness.Offset)
            Bound = &Op;
      ASSERT_NE(Bound, nullptr);
      if (Occurrence.OutputMayDepend) {
        EXPECT_EQ(Bound->Opcode, neverd::NdOp::INT_ADD);
      } else {
        ASSERT_EQ(Bound->Opcode, neverd::NdOp::COPY);
        ASSERT_EQ(Bound->NumInputs, 1);
        EXPECT_TRUE(Bound->Inputs[0].isConst());
        EXPECT_EQ(Bound->Inputs[0].ConstVal, Occurrence.TargetVA);
        EXPECT_EQ(Bound->Inputs[0].Provenance, Occurrence.Provenance);
        EXPECT_EQ(Bound->Inputs[0].AddressOwnerVA, Occurrence.TargetOwnerVA);
      }
    }
    EXPECT_GT(Certificates, 0u);
  }
}

TEST(JTE_ScalarProof, UnsignedMagicRemainderRequiresExactQuotient) {
  using neverd::MedOp;
  using neverd::MedVar;
  using neverd::NdOp;
  auto temp = [](int Id, uint16_t Size) {
    MedVar Value;
    Value.Kind = MedVar::Temp;
    Value.Id = Id;
    Value.SSAVer = 1;
    Value.Size = Size;
    return Value;
  };
  auto scalar = [](uint64_t Bits, uint16_t Size) {
    return MedVar::makeConst(Bits, Size,
                             neverd::ConstantAddressProvenance::Scalar);
  };
  const MedVar X = temp(1, 4);
  std::vector<MedOp> Ops;
  auto add = [&](NdOp Opcode, MedVar Output,
                 std::initializer_list<MedVar> Inputs) {
    MedOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    for (const MedVar &Input : Inputs)
      Op.addInput(Input);
    Ops.push_back(std::move(Op));
  };
  add(NdOp::INT_ZEXT, temp(2, 8), {X});
  add(NdOp::INT_ZEXT, temp(3, 8), {scalar(0xaaaaaaab, 4)});
  add(NdOp::INT_MULT, temp(4, 8), {temp(2, 8), temp(3, 8)});
  add(NdOp::SUBBYTES, temp(5, 4), {temp(4, 8), scalar(4, 4)});
  add(NdOp::INT_RIGHT, temp(6, 4), {temp(5, 4), scalar(1, 4)});
  add(NdOp::INT_LEFT, temp(7, 4), {temp(6, 4), scalar(1, 4)});
  add(NdOp::INT_ADD, temp(8, 4), {temp(6, 4), temp(7, 4)});
  add(NdOp::INT_SUB, temp(9, 4), {X, temp(8, 4)});
  auto lookup = [&](const MedVar &Value) -> const MedOp * {
    for (const MedOp &Op : Ops)
      if (Op.Output == Value)
        return &Op;
    return nullptr;
  };
  auto constant = [](const MedVar &Value) -> std::optional<uint64_t> {
    if (Value.isConst() &&
        Value.Provenance == neverd::ConstantAddressProvenance::Scalar)
      return Value.ConstVal;
    return std::nullopt;
  };
  auto proves = [&]() {
    return neverd::detail::provesUnsignedMagicRemainder(temp(9, 4), lookup,
                                                        constant);
  };
  ASSERT_TRUE(proves());

  Ops[1].Inputs[0] = scalar(0xcccccccd, 4);
  Ops[4].Inputs[1] = scalar(2, 4);
  Ops[5].Inputs[1] = scalar(2, 4);
  EXPECT_TRUE(proves()) << "the same proof covers a five-way selector";
  Ops[1].Inputs[0] = scalar(0xaaaaaaab, 4);
  Ops[4].Inputs[1] = scalar(1, 4);
  Ops[5].Inputs[1] = scalar(1, 4);

  // The same quotient can be multiplied by six through a factored LEA-style
  // DAG rather than one multiply: (q + 2*q) << 1.
  Ops[4].Inputs[1] = scalar(2, 4);
  add(NdOp::INT_LEFT, temp(10, 4), {temp(8, 4), scalar(1, 4)});
  Ops[7].Inputs[1] = temp(10, 4);
  EXPECT_TRUE(proves());
  Ops[5].Inputs[1] = scalar(2, 4);
  EXPECT_FALSE(proves()) << "a wrong factored divisor cannot prove a bound";
  Ops[5].Inputs[1] = scalar(1, 4);
  Ops[6].Inputs[0] = temp(11, 4);
  EXPECT_FALSE(proves()) << "each factor must use the same quotient";
  Ops[6].Inputs[0] = temp(6, 4);
  Ops[7].Inputs[1] = temp(8, 4);
  Ops.pop_back();
  Ops[4].Inputs[1] = scalar(1, 4);

  Ops[1].Inputs[0] = scalar(0xaaaaaaac, 4);
  EXPECT_FALSE(proves()) << "a nearby multiplier is not a quotient proof";
  Ops[1].Inputs[0] = scalar(0xaaaaaaab, 4);
  Ops[1].Inputs[0].Provenance = neverd::ConstantAddressProvenance::DataAddress;
  EXPECT_FALSE(proves()) << "an address occurrence is not a scalar multiplier";
  Ops[1].Inputs[0] = scalar(0xaaaaaaab, 4);
  Ops[3].Inputs[1] = scalar(0, 4);
  EXPECT_FALSE(proves()) << "the low product word is not the quotient";
  Ops[3].Inputs[1] = scalar(4, 4);
  Ops[6].Inputs[1] = temp(10, 4);
  EXPECT_FALSE(proves()) << "both quotient factors must be identical";
}

TEST_F(JTE_ARM32, ScalarRecordLaneRejectsIncompletePointerEvidence) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "cross-target Clang unavailable";
  const fs::path Source = tmpFile("scalar_record.c");
  const fs::path Object = tmpFile("scalar_record.o");
  {
    std::ofstream File(Source);
    File << R"(
struct record { const int *p; unsigned k; };
static const int a[6] = {3, 9, 27, 81, 243, 729};
static const int b[6] = {5, 25, 125, 625, 3125, 15625};
static const struct record records[2] = {{a, 7u}, {b, 11u}};
int scalar_record(int input) {
  unsigned value = (unsigned)input;
  for (int i = 0; i < 90; ++i) {
    const struct record *r = &records[(value >> 1) & 1u];
    value = value * 131u + (unsigned)r->p[value % 6u] + r->k * (unsigned)i;
  }
  return (int)value;
}
)";
  }
  auto Compiled =
      exec(NEVERD_TEST_CLANG, {"-target", "armv7-linux-gnueabi", "-O2", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_EQ(Compiled.exitCode, 0) << Compiled.err;
  auto ImageOrErr = neverd::loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  auto &Image = *ImageOrErr;
  ASSERT_EQ(Image.DataPtrRelocSlots.size(), 2u);
  auto Records = std::find_if(
      Image.Segments.begin(), Image.Segments.end(), [&](const auto &S) {
        return S.contains(*Image.DataPtrRelocSlots.begin());
      });
  ASSERT_NE(Records, Image.Segments.end());
  ASSERT_TRUE(Records->isWritable());
  // The loader maps the object's .data.rel.ro read-only once relocated, which
  // supplies the immutable-source contract separately from pointer evidence.
  EXPECT_TRUE(Records->ReadOnlyAfterRelocations);
  EXPECT_TRUE(Image.readOnlyAfterRelocations(Records->VA, Records->Size));
  auto Valid = runPipelineWithEvidenceBudget(Image, 256);
  ASSERT_TRUE(Valid.Result.Success) << Valid.Result.Error;

  // Without its relocation the record's pointer is the word the file stores,
  // as any unrelocated data word is. The lift keeps that word, and the other
  // record still points to its array.
  const uint64_t MissingSlot = *Image.DataPtrRelocSlots.begin();
  Image.DataPtrRelocSlots.erase(MissingSlot);
  auto Incomplete = runPipelineWithEvidenceBudget(Image, 256);
  ASSERT_TRUE(Incomplete.Result.Success) << Incomplete.Result.Error;
  EXPECT_EQ(pointerFields(Incomplete.LLVMIR) + 1, pointerFields(Valid.LLVMIR))
      << Incomplete.LLVMIR;
  Image.DataPtrRelocSlots.insert(MissingSlot);

  Image.CodePtrRelocSlots.insert(MissingSlot);
  auto Conflicting = runPipelineWithEvidenceBudget(Image, 256);
  EXPECT_FALSE(Conflicting.Result.Success)
      << "a conflicting code/data slot cannot certify scalar array data";
}

TEST_F(JTE_ARM32,
       RelativeLiteralUsesAppliedSlotsAndPublishesEveryReachingField) {
  auto ImageOrErr = neverd::loadBinary(rel32ReachingARMObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  const neverd::RelocationEntry *RawA = nullptr;
  const neverd::RelocationEntry *RawB = nullptr;
  for (const neverd::RelocationEntry &Reloc : Image.Relocations) {
    if (Reloc.SymbolName == "arm_rel32_offset_target_a")
      RawA = &Reloc;
    else if (Reloc.SymbolName == "arm_rel32_offset_target_b")
      RawB = &Reloc;
  }
  ASSERT_NE(RawA, nullptr);
  ASSERT_NE(RawB, nullptr);
  EXPECT_EQ(RawA->Address, RawB->Address)
      << "the fixture must keep equal raw section-relative r_offsets";
  EXPECT_NE(RawA->SectionName, RawB->SectionName);

  auto appliedSlotsFor = [&](const char *TargetName) {
    const neverd::Symbol *Target = Image.findSymbol(TargetName);
    EXPECT_NE(Target, nullptr) << TargetName;
    std::vector<neverd::va_t> Slots;
    if (!Target)
      return Slots;
    for (const auto &[Slot, Field] : Image.ARMRelativeLiteralFields)
      if (Field.TargetVA == Target->Addr)
        Slots.push_back(Slot);
    return Slots;
  };
  const std::vector<neverd::va_t> AppliedA =
      appliedSlotsFor("arm_rel32_offset_target_a");
  const std::vector<neverd::va_t> AppliedB =
      appliedSlotsFor("arm_rel32_offset_target_b");
  ASSERT_EQ(AppliedA.size(), 1u);
  ASSERT_EQ(AppliedB.size(), 1u);
  EXPECT_NE(AppliedA.front(), AppliedB.front());
  EXPECT_TRUE(AppliedA.front() != RawA->Address ||
              AppliedB.front() != RawB->Address)
      << "at least one mapped SlotVA must differ from its raw r_offset";

  auto buildFunction = [&](const char *Name) {
    const neverd::Symbol *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr) << Name;
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::ARM));
    neverd::CFGBuilder Builder;
    return Function ? Builder.build(Image, Decoder, Function->Addr, Name)
                    : neverd::LowFunc{};
  };
  auto outputCertificates = [&](const neverd::LowFunc &Function,
                                const char *TargetName) {
    const neverd::Symbol *Target = Image.findSymbol(TargetName);
    EXPECT_NE(Target, nullptr) << TargetName;
    std::vector<const neverd::RelocatedInstructionAddressOccurrence *> Found;
    if (!Target)
      return Found;
    for (const auto &Occurrence :
         Function.RelocatedInstructionAddressOccurrences)
      if (Occurrence.DefinesOutput && Occurrence.TargetVA == Target->Addr)
        Found.push_back(&Occurrence);
    return Found;
  };

  const neverd::LowFunc FunctionA = buildFunction("arm_rel32_same_offset_a");
  const auto CertificatesA =
      outputCertificates(FunctionA, "arm_rel32_offset_target_a");
  ASSERT_EQ(CertificatesA.size(), 1u);
  EXPECT_EQ(CertificatesA.front()->FieldVA, AppliedA.front());
  EXPECT_FALSE(CertificatesA.front()->OutputMayDepend);

  const neverd::LowFunc FunctionB = buildFunction("arm_rel32_same_offset_b");
  const auto CertificatesB =
      outputCertificates(FunctionB, "arm_rel32_offset_target_b");
  ASSERT_EQ(CertificatesB.size(), 1u);
  EXPECT_EQ(CertificatesB.front()->FieldVA, AppliedB.front());
  EXPECT_FALSE(CertificatesB.front()->OutputMayDepend);

  const neverd::LowFunc TwoSources =
      buildFunction("arm_rel32_same_target_two_literals");
  const auto Certificates =
      outputCertificates(TwoSources, "arm_rel32_two_literal_target");
  ASSERT_EQ(Certificates.size(), 2u)
      << "both reaching literal fields must remain public provenance";
  std::set<neverd::va_t> FieldVAs;
  for (const neverd::RelocatedInstructionAddressOccurrence *Occurrence :
       Certificates) {
    EXPECT_FALSE(Occurrence->OutputMayDepend);
    FieldVAs.insert(Occurrence->FieldVA);
  }
  EXPECT_EQ(FieldVAs.size(), 2u);
}

TEST_F(JTE_ARM32,
       EquivalentRelativeLiteralFieldsDoNotAbandonModuleArbitration) {
  auto LLVM = liftToLLVMIRUnopt(rel32MultipleSourcesARMObj());
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;

  const std::string Escaped =
      llvmFunctionBody(LLVM.out, "arm_rel32_two_source_dispatch_a");
  ASSERT_FALSE(Escaped.empty()) << LLVM.out;
  EXPECT_EQ(Escaped.find("switch i"), std::string::npos) << Escaped;
  EXPECT_NE(Escaped.find("llvm.trap"), std::string::npos) << Escaped;

  const std::string Independent =
      llvmFunctionBody(LLVM.out, "arm_rel32_two_source_dispatch_b");
  ASSERT_FALSE(Independent.empty()) << LLVM.out;
  EXPECT_NE(Independent.find("switch i"), std::string::npos) << Independent;
  EXPECT_NE(Independent.find("i32 0, label"), std::string::npos) << Independent;
  EXPECT_NE(Independent.find("i32 1, label"), std::string::npos) << Independent;
}

static fs::path relocationFreeLiteralARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_arm_relocation_free_literal.o";
}

/// The relocation-free literal certificates CFGBuilder publishes for \p Name.
static std::vector<neverd::RelocatedInstructionAddressOccurrence>
relocationFreeLiterals(const neverd::BinaryImage &Image, const char *Name,
                       neverd::LowFunc *LowOut = nullptr) {
  std::vector<neverd::RelocatedInstructionAddressOccurrence> Found;
  const neverd::Symbol *Function = Image.findSymbol(Name);
  EXPECT_NE(Function, nullptr) << Name;
  if (!Function)
    return Found;
  neverd::Decoder Decoder;
  EXPECT_TRUE(Decoder.init(neverd::Arch::ARM));
  neverd::CFGBuilder Builder;
  neverd::LowFunc Low = Builder.build(Image, Decoder, Function->Addr, Name);
  for (const auto &Occurrence : Low.RelocatedInstructionAddressOccurrences)
    if (Occurrence.Authority ==
        neverd::RelocatedInstructionAddressProofKind::ARMRelocationFreeLiteral)
      Found.push_back(Occurrence);
  if (LowOut)
    *LowOut = std::move(Low);
  return Found;
}

// The assembler resolves a literal naming a function in its own section, so
// the object carries no relocation for it.  PC + literal is still that
// function's address, and MedIR receives it as one.
TEST_F(JTE_ARM32, UnrelocatedLiteralAddsToTheFunctionItNames) {
  auto ImageOrErr = neverd::loadBinary(relocationFreeLiteralARMObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  ASSERT_TRUE(Image.ObjectRelocationWriteBytes);
  const neverd::Symbol *Function = Image.findSymbol("arm_local_fp");
  const neverd::Symbol *Target = Image.findSymbol("arm_local_target");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Target, nullptr);

  neverd::LowFunc Low;
  const auto Found = relocationFreeLiterals(Image, "arm_local_fp", &Low);
  ASSERT_EQ(Found.size(), 1u);
  const neverd::RelocatedInstructionAddressOccurrence &Literal = Found.front();
  EXPECT_FALSE(Literal.OutputMayDepend);
  EXPECT_EQ(Literal.TargetVA, Target->Addr);
  EXPECT_EQ(Literal.FieldVA, neverd::InvalidVA);
  EXPECT_EQ(Literal.LiteralVA, Function->Addr + 12);
  EXPECT_EQ(Literal.Provenance, neverd::ConstantAddressProvenance::CodeAddress);
  EXPECT_EQ(Literal.OutputOpcode, neverd::NdOp::INT_ADD);

  neverd::LowToMedConverter Converter;
  Converter.setBinaryImage(&Image);
  const neverd::MedFunc Med =
      Converter.convert(Low, neverd::Arch::ARM, neverd::BinaryFormat::ELF);
  const neverd::MedOp *Bound = nullptr;
  for (const auto &Block : Med.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Addr == Literal.InstructionAddr && Op.OriginSeq == Literal.OpSeq)
        Bound = &Op;
  ASSERT_NE(Bound, nullptr);
  ASSERT_EQ(Bound->Opcode, neverd::NdOp::COPY);
  ASSERT_EQ(Bound->NumInputs, 1);
  EXPECT_TRUE(Bound->Inputs[0].isConst());
  EXPECT_EQ(Bound->Inputs[0].ConstVal, Target->Addr);
  EXPECT_EQ(Bound->Inputs[0].Provenance,
            neverd::ConstantAddressProvenance::CodeAddress);
  EXPECT_EQ(Bound->Inputs[0].AddressOwnerVA, Literal.TargetOwnerVA);
}

// A relocation-free literal is an address only when it reaches the PC ADD on
// every path, lands inside the ADD's section, and the object's complete
// relocation footprint shows no relocation writes it.
TEST_F(JTE_ARM32, UnrelocatedLiteralNeedsEveryPartOfItsProof) {
  auto ImageOrErr = neverd::loadBinary(relocationFreeLiteralARMObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  const auto Bypass = relocationFreeLiterals(Image, "arm_local_fp_bypass");
  ASSERT_EQ(Bypass.size(), 1u);
  EXPECT_TRUE(Bypass.front().OutputMayDepend);
  EXPECT_TRUE(relocationFreeLiterals(Image, "arm_local_plain_literal").empty());
  EXPECT_TRUE(relocationFreeLiterals(Image, "arm_local_outside").empty());

  Image.ObjectRelocationWriteBytes.reset();
  EXPECT_TRUE(relocationFreeLiterals(Image, "arm_local_fp").empty());
}

TEST_F(JTE_ARM32, UnrelocatedLiteralPrintsAsTheFunction) {
  auto R = decompileToHighC(relocationFreeLiteralARMObj());
  ASSERT_EQ(R.exitCode, 0) << "Decompile failed: " << R.err;
  std::ifstream IFS(tmpFile("decompiled_high.c"));
  ASSERT_TRUE(IFS) << "C output file not created";
  std::ostringstream SS;
  SS << IFS.rdbuf();
  const std::string C = SS.str();
  auto Body = [&](const char *Name) {
    const size_t Start = C.find(std::string(" ") + Name + "(");
    if (Start == std::string::npos)
      return std::string();
    return C.substr(Start, C.find("\n}", Start) - Start);
  };
  const std::string Named = Body("arm_local_fp");
  ASSERT_FALSE(Named.empty()) << C;
  EXPECT_NE(Named.find("arm_local_target"), std::string::npos) << Named;
  const std::string Outside = Body("arm_local_outside");
  ASSERT_FALSE(Outside.empty()) << C;
  EXPECT_EQ(Outside.find("arm_local_target"), std::string::npos) << Outside;
}

// The static linker resolves a PC-relative literal against the linked image's
// fixed layout, so PC plus the literal names one data address.  It does even
// where the PC of `ldr r0, [pc, r0]` lands on the literal word itself, as in
// a getter whose literal follows its `bx lr`.
TEST_F(JTE_ARM32, LinkedLiteralAddsToTheDataItNames) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "requires cross-target Clang and ld.lld";
  const auto Source = tmpFile("linked_literal.c");
  const auto Object = tmpFile("linked_literal.o");
  const auto Library = tmpFile("linked_literal.so");
  std::ofstream(Source) << "static int counter = 5;\n"
                           "int get(void) { return counter; }\n"
                           "void set(int v) { counter = v; }\n";
  const auto Compile = exec(
      NEVERD_TEST_CLANG, {"--target=armv7-linux-gnueabi", "-marm", "-fPIC",
                          "-O2", "-c", Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Compile.ok()) << Compile.err;
  const auto Link =
      exec("ld.lld", {"-shared", Object.string(), "-o", Library.string()});
  ASSERT_TRUE(Link.ok()) << Link.err;
  auto ImageOrErr = neverd::loadBinary(Library);
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Get = Image.findSymbol("get");
  const neverd::Symbol *Counter = Image.findSymbol("counter");
  ASSERT_NE(Get, nullptr);
  ASSERT_NE(Counter, nullptr);
  auto LinkedLiterals = [&](neverd::LowFunc *LowOut) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(neverd::Arch::ARM));
    neverd::CFGBuilder Builder;
    neverd::LowFunc Low = Builder.build(Image, Decoder, Get->Addr, "get");
    std::vector<neverd::RelocatedInstructionAddressOccurrence> Found;
    for (const auto &Occurrence : Low.RelocatedInstructionAddressOccurrences)
      if (Occurrence.Authority ==
          neverd::RelocatedInstructionAddressProofKind::ARMLinkedLiteral)
        Found.push_back(Occurrence);
    if (LowOut)
      *LowOut = std::move(Low);
    return Found;
  };

  neverd::LowFunc Low;
  const auto Found = LinkedLiterals(&Low);
  ASSERT_EQ(Found.size(), 1u);
  const neverd::RelocatedInstructionAddressOccurrence &Literal = Found.front();
  EXPECT_FALSE(Literal.OutputMayDepend);
  EXPECT_EQ(Literal.TargetVA, Counter->Addr);
  EXPECT_EQ(Literal.Provenance, neverd::ConstantAddressProvenance::DataAddress);
  EXPECT_EQ(Literal.LiteralVA, Literal.InstructionAddr + 8)
      << "the second load's PC is the literal's own address";

  // MedIR loads from the exact address: the proven sum feeds the load
  // directly once propagation folds it.
  neverd::LowToMedConverter Converter;
  Converter.setBinaryImage(&Image);
  const neverd::MedFunc Med =
      Converter.convert(Low, neverd::Arch::ARM, neverd::BinaryFormat::ELF);
  const neverd::MedOp *Load = nullptr;
  for (const auto &Block : Med.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == neverd::NdOp::LOAD && Op.NumInputs >= 1 &&
          Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == Counter->Addr)
        Load = &Op;
  ASSERT_NE(Load, nullptr);
  EXPECT_EQ(Load->Inputs[0].Provenance,
            neverd::ConstantAddressProvenance::DataAddress);
  EXPECT_EQ(Load->Inputs[0].AddressOwnerVA, Literal.TargetOwnerVA);

  // The lifted getter loads the variable, not an address computed from where
  // the copied code sat.
  const auto LLVM = liftToLLVMIRUnopt(Library);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  const std::string Getter = llvmFunctionBody(LLVM.out, "get");
  ASSERT_FALSE(Getter.empty()) << LLVM.out;
  EXPECT_EQ(Getter.find("getelementptr"), std::string::npos) << Getter;
  EXPECT_NE(Getter.find("@__nd_data_" + llvm::utohexstr(Counter->Addr)),
            std::string::npos)
      << Getter;

  // A relocation on the literal word withdraws the proof.
  neverd::RelocationEntry Relocation;
  Relocation.Address = Literal.LiteralVA;
  Relocation.Type = llvm::ELF::R_ARM_RELATIVE;
  Image.Relocations.push_back(Relocation);
  EXPECT_TRUE(LinkedLiterals(nullptr).empty());
}

static fs::path worldClassARMObj() {
  return fs::path(TEST_OBJ_DIR) / "test_jumptable_worldclass_arm.o";
}

TEST_F(JTE_ARM32, WorldClassAllStagesSucceed) {
  verifyAllStages(worldClassARMObj());
}

TEST_F(JTE_ARM32, WorldClassNoVerifierErrors) {
  verifyLLVMIRNoVerifierErrors(worldClassARMObj());
}

TEST_F(JTE_ARM32, WorldClassRecoversControlFlow) {
  auto R = liftToLLVMIR(worldClassARMObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  // ARM32 may lower some tables to compare chains; require at least one real
  // switch dispatch to survive across the four adversarial functions.
  EXPECT_TRUE(R.contains("switch i"))
      << "Expected at least one recovered switch on ARM32:\n"
      << R.out;
}

TEST_F(JTE_X86_64, MaskBoundAcceptsBitSetBeforeNegativeOffset) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;

  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_or_negative_offset");
  const neverd::Symbol *TableSymbol =
      Image.findSymbol("jt_identity_mask_or_negative_offset_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(TableSymbol, nullptr);
  ASSERT_EQ(TableSymbol->Size, 8u * 4u);
  EXPECT_EQ(std::count_if(Image.RelCodeRelocSlots.begin(),
                          Image.RelCodeRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= TableSymbol->Addr &&
                                   Slot < TableSymbol->Addr + TableSymbol->Size;
                          }),
            8)
      << "the odd poison slots must be real adjacent code relocations";

  auto SymbolAddress = [&](const char *Name) {
    const neverd::Symbol *Symbol = Image.findSymbol(Name);
    EXPECT_NE(Symbol, nullptr) << Name;
    return Symbol ? Symbol->Addr : neverd::va_t{0};
  };
  const std::vector<neverd::va_t> ExpectedTargets = {
      SymbolAddress("jt_identity_mask_or_negative_case0"),
      SymbolAddress("jt_identity_mask_or_negative_case2"),
      SymbolAddress("jt_identity_mask_or_negative_case4"),
      SymbolAddress("jt_identity_mask_or_negative_case6")};
  const std::vector<neverd::va_t> PoisonTargets = {
      SymbolAddress("jt_identity_mask_or_negative_poison1"),
      SymbolAddress("jt_identity_mask_or_negative_poison3"),
      SymbolAddress("jt_identity_mask_or_negative_poison5"),
      SymbolAddress("jt_identity_mask_or_negative_poison7")};

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const neverd::JumpTable &Table = Low.JumpTables.front();
  EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{0, 2, 4, 6}));
  EXPECT_TRUE(Table.HasDispatchSlotMap);
  EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 2, 4, 6}));
  EXPECT_EQ(Table.Targets, ExpectedTargets)
      << "the low-bit OR proves only the four even physical coordinates";
  for (neverd::va_t Poison : PoisonTargets)
    EXPECT_EQ(std::find(Table.Targets.begin(), Table.Targets.end(), Poison),
              Table.Targets.end())
        << "an adjacent odd poison slot was published";
}

TEST_F(JTE_X86_64, MaskKnownOneWitnessDoesNotLeakFromUnrelatedSiblingPath) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_or_unrelated_sibling");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_mask_or_unrelated_sibling_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 8u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            8)
      << "the regression requires eight physical code-pointer slots";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  size_t Mask7Count = 0;
  bool SawOrOne = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      auto HasScalar = [&](uint64_t Value) {
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isConst() && Op.Inputs[I].Offset == Value)
            return true;
        return false;
      };
      Mask7Count += Op.Opcode == neverd::NdOp::INT_AND && HasScalar(7);
      SawOrOne |= Op.Opcode == neverd::NdOp::INT_OR && HasScalar(1);
    }
  ASSERT_GE(Mask7Count, 2u)
      << "both the dispatch mask and reachable sibling mask must be decoded";
  ASSERT_TRUE(SawOrOne)
      << "the unrelated sibling must expose a real known-one producer";

  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const neverd::JumpTable &JumpTable = Low.JumpTables.front();
  EXPECT_EQ(JumpTable.Targets.size(), 8u)
      << "the sibling OR must not narrow the independent x&7 selector";
  EXPECT_EQ(JumpTable.CaseLabels,
            (std::vector<int64_t>{0, 1, 2, 3, 4, 5, 6, 7}));
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JTE_X86_64, MaskKnownOneFixedPointRejectsSelfBootstrappedProducer) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_or_fp_self_bootstrap");
  const neverd::Symbol *Table =
      Image.findSymbol("jt_identity_mask_or_fp_self_bootstrap_table");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Table, nullptr);
  ASSERT_EQ(Table->Size, 8u * 8u);
  EXPECT_EQ(std::count_if(Image.CodePtrRelocSlots.begin(),
                          Image.CodePtrRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= Table->Addr &&
                                   Slot < Table->Addr + Table->Size;
                          }),
            8)
      << "the provisional proposal must expose all eight physical targets";

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  bool SawOrOne = false;
  bool SawMask7 = false;
  bool SawSubtractOne = false;
  const neverd::LowBlock *Dispatch = nullptr;
  neverd::va_t DispatchAddr = neverd::InvalidVA;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      auto HasScalar = [&](uint64_t Value) {
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isConst() && Op.Inputs[I].Offset == Value)
            return true;
        return false;
      };
      SawOrOne |= Op.Opcode == neverd::NdOp::INT_OR && HasScalar(1);
      SawMask7 |= Op.Opcode == neverd::NdOp::INT_AND && HasScalar(7);
      SawSubtractOne |= Op.Opcode == neverd::NdOp::INT_SUB && HasScalar(1);
      if (Op.Opcode == neverd::NdOp::INDIR_BR) {
        ASSERT_EQ(Dispatch, nullptr)
            << "the fixture must contain one indirect dispatch";
        Dispatch = &Block;
        DispatchAddr = Op.Addr;
      }
    }
  ASSERT_TRUE(SawOrOne);
  ASSERT_TRUE(SawMask7);
  ASSERT_TRUE(SawSubtractOne)
      << "case two must contain the complete (x|1)&7; -1 producer";

  ASSERT_NE(Dispatch, nullptr);
  EXPECT_TRUE(hasNoProvedSuccessor(Low, *Dispatch));
  EXPECT_EQ(Low.UnsafeIndirectBranchAddresses.count(DispatchAddr), 1u);
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.JumpTables.empty())
      << "a provisional case edge cannot authenticate the known-one producer "
         "that would keep that same case reachable";
}

TEST_F(JTE_X86_64, MaskKnownOneLineageIgnoresPrunedProvisionalSibling) {
  auto ImageOrErr = neverd::loadBinary(identityCfgLaneObj());
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  neverd::BinaryImage &Image = *ImageOrErr;
  const neverd::Symbol *Function =
      Image.findSymbol("jt_identity_mask_or_pruned_sibling_clean");
  const neverd::Symbol *TableSymbol =
      Image.findSymbol("jt_identity_mask_or_pruned_sibling_clean_table");
  const neverd::Symbol *FirstCase =
      Image.findSymbol("jt_identity_mask_or_pruned_sibling_case0");
  const neverd::Symbol *SiblingBegin =
      Image.findSymbol("jt_identity_mask_or_pruned_sibling_begin");
  const neverd::Symbol *SiblingEnd =
      Image.findSymbol("jt_identity_mask_or_pruned_sibling_end");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(TableSymbol, nullptr);
  ASSERT_NE(FirstCase, nullptr);
  ASSERT_NE(SiblingBegin, nullptr);
  ASSERT_NE(SiblingEnd, nullptr);
  ASSERT_LT(Function->Addr, FirstCase->Addr);
  ASSERT_LT(SiblingBegin->Addr, SiblingEnd->Addr);
  ASSERT_EQ(TableSymbol->Size, 8u * 4u);
  EXPECT_EQ(std::count_if(Image.RelCodeRelocSlots.begin(),
                          Image.RelCodeRelocSlots.end(),
                          [&](neverd::va_t Slot) {
                            return Slot >= TableSymbol->Addr &&
                                   Slot < TableSymbol->Addr + TableSymbol->Size;
                          }),
            8)
      << "the four excluded odd slots must be genuine adjacent code "
         "relocations";

  auto SymbolAddress = [&](const char *Name) {
    const neverd::Symbol *Symbol = Image.findSymbol(Name);
    EXPECT_NE(Symbol, nullptr) << Name;
    return Symbol ? Symbol->Addr : neverd::va_t{0};
  };
  const std::vector<neverd::va_t> ExpectedTargets = {
      SymbolAddress("jt_identity_mask_or_pruned_sibling_case0"),
      SymbolAddress("jt_identity_mask_or_pruned_sibling_case2"),
      SymbolAddress("jt_identity_mask_or_pruned_sibling_case4"),
      SymbolAddress("jt_identity_mask_or_pruned_sibling_case6")};
  const std::vector<neverd::va_t> PoisonTargets = {
      SymbolAddress("jt_identity_mask_or_pruned_sibling_poison1"),
      SymbolAddress("jt_identity_mask_or_pruned_sibling_poison3"),
      SymbolAddress("jt_identity_mask_or_pruned_sibling_poison5"),
      SymbolAddress("jt_identity_mask_or_pruned_sibling_poison7")};

  neverd::Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Image.Arch, Image.Mode));
  neverd::CFGBuilder Builder;
  const neverd::LowFunc Low =
      Builder.build(Image, Decoder, Function->Addr, Function->Name);

  bool SawCleanOrOne = false;
  bool SawCleanMaskSeven = false;
  bool SawCleanSubtractOne = false;
  bool RetainedPrunedSibling = false;
  for (const neverd::LowBlock &Block : Low.Blocks)
    for (const neverd::LowOp &Op : Block.Ops) {
      auto HasScalar = [&](uint64_t Value) {
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isConst() && Op.Inputs[I].Offset == Value)
            return true;
        return false;
      };
      if (Op.Addr >= Function->Addr && Op.Addr < FirstCase->Addr) {
        SawCleanOrOne |= Op.Opcode == neverd::NdOp::INT_OR && HasScalar(1);
        SawCleanMaskSeven |= Op.Opcode == neverd::NdOp::INT_AND && HasScalar(7);
        SawCleanSubtractOne |=
            Op.Opcode == neverd::NdOp::INT_SUB && HasScalar(1);
      }
      RetainedPrunedSibling |=
          Op.Addr >= SiblingBegin->Addr && Op.Addr < SiblingEnd->Addr;
    }
  ASSERT_TRUE(SawCleanOrOne);
  ASSERT_TRUE(SawCleanMaskSeven);
  ASSERT_TRUE(SawCleanSubtractOne)
      << "the entry graph must contain its complete independent sparse proof";
  EXPECT_FALSE(RetainedPrunedSibling)
      << "the unrelated OR recipe must disappear with its provisional odd "
         "case root";

  ASSERT_EQ(Low.JumpTables.size(), 1u)
      << "removing the unrelated sibling root must not remove the clean "
         "selector's witness";
  const neverd::JumpTable &Table = Low.JumpTables.front();
  ASSERT_EQ(Table.Targets.size(), 4u);
  EXPECT_EQ(Table.Targets, ExpectedTargets);
  EXPECT_EQ(Table.CaseLabels, (std::vector<int64_t>{0, 2, 4, 6}));
  EXPECT_TRUE(Table.HasDispatchSlotMap);
  ASSERT_EQ(Table.SlotIndices.size(), 4u);
  EXPECT_EQ(Table.SlotIndices, (std::vector<uint32_t>{0, 2, 4, 6}));
  for (neverd::va_t Poison : PoisonTargets)
    EXPECT_EQ(std::find(Table.Targets.begin(), Table.Targets.end(), Poison),
              Table.Targets.end())
        << "a provisional odd sibling escaped the exact sparse domain";
  EXPECT_FALSE(lowFunctionHasOpcode(Low, neverd::NdOp::INDIR_CALL));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}
