//===- ARM32_PredicatedStackTests.cpp - Predicated push and pop ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// Capstone spells a predicated push or pop `pushne`/`popne`, and `popne.w`
// inside a Thumb-2 IT block.  Every register it lists is transferred through
// sp, the first one is no base register, and a listed pc makes a pop a
// return.
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/lift/ARM/ARMLifter.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

/// The ops the A32 instruction \p Bytes lifts to.
std::vector<LowOp> liftA32(llvm::ArrayRef<uint8_t> Bytes) {
  Decoder Dec;
  EXPECT_TRUE(Dec.init(Arch::ARM, InstructionMode::ARM));
  DecodedInsn Insn{};
  EXPECT_EQ(Dec.decodeOne(Bytes.data(), Bytes.size(), 0x1000, Insn),
            Bytes.size());
  ARMLifter L(Arch::ARM, InstructionMode::ARM);
  std::vector<LowOp> Ops;
  EXPECT_NO_THROW(L.lift(Insn.Raw, Ops));
  return Ops;
}

bool writes(const std::vector<LowOp> &Ops, uint64_t Reg) {
  for (const LowOp &Op : Ops)
    if (Op.Output.isReg() && Op.Output.Offset == Reg)
      return true;
  return false;
}

size_t count(const std::vector<LowOp> &Ops, NdOp Opcode) {
  size_t N = 0;
  for (const LowOp &Op : Ops)
    N += Op.Opcode == Opcode;
  return N;
}

TEST(ARM32PredicatedStack, PredicatedPopTransfersThroughSp) {
  // popne {r4, pc}: a conditional return.
  const uint8_t Return[] = {0x10, 0x80, 0xbd, 0x18};
  std::vector<LowOp> Ops = liftA32(Return);
  EXPECT_EQ(count(Ops, NdOp::RETURN), 1u);
  EXPECT_EQ(count(Ops, NdOp::INDIR_BR), 0u);
  EXPECT_EQ(count(Ops, NdOp::LOAD), 2u);
  EXPECT_TRUE(writes(Ops, armreg::SP));
  EXPECT_TRUE(writes(Ops, armreg::R4));

  // popne {r4, r5}
  const uint8_t Restore[] = {0x30, 0x00, 0xbd, 0x18};
  Ops = liftA32(Restore);
  EXPECT_EQ(count(Ops, NdOp::LOAD), 2u);
  EXPECT_TRUE(writes(Ops, armreg::SP));
  EXPECT_TRUE(writes(Ops, armreg::R4));
  EXPECT_TRUE(writes(Ops, armreg::R5));

  // ldrne r4, [sp], #4, which Capstone spells popne {r4}.
  const uint8_t Single[] = {0x04, 0x40, 0x9d, 0x14};
  Ops = liftA32(Single);
  EXPECT_EQ(count(Ops, NdOp::LOAD), 1u);
  EXPECT_TRUE(writes(Ops, armreg::SP));
  EXPECT_TRUE(writes(Ops, armreg::R4));
}

TEST(ARM32PredicatedStack, PredicatedPushTransfersThroughSp) {
  // pushne {r4, r5} stores both registers below sp and changes no r4.
  const uint8_t Save[] = {0x30, 0x00, 0x2d, 0x19};
  const std::vector<LowOp> Ops = liftA32(Save);
  EXPECT_EQ(count(Ops, NdOp::STORE), 2u);
  EXPECT_TRUE(writes(Ops, armreg::SP));
  EXPECT_FALSE(writes(Ops, armreg::R4));
}

/// The condition the Thumb instruction \p Bytes at \p Addr decodes with.
ARMCC_CondCodes thumbCondition(Decoder &Dec, llvm::ArrayRef<uint8_t> Bytes,
                               va_t Addr) {
  DecodedInsn Insn{};
  EXPECT_EQ(Dec.decodeOne(Bytes.data(), Bytes.size(), Addr, Insn),
            Bytes.size());
  return Insn.Raw && Insn.Raw->detail ? Insn.Raw->detail->arm.cc
                                      : ARMCC_Invalid;
}

TEST(ARM32PredicatedStack, ThumbITConditionsHoldAcrossOtherDecodes) {
  // itttt eq; addeq sp, #8; popeq.w {r4, lr}; addeq sp, #8; bxeq lr, as the
  // image holds them.
  const uint8_t Block[] = {0x01, 0xbf, 0x02, 0xb0, 0xbd, 0xe8,
                           0x10, 0x40, 0x02, 0xb0, 0x70, 0x47};
  const uint8_t AddSp[] = {0x02, 0xb0};
  const uint8_t Pop[] = {0xbd, 0xe8, 0x10, 0x40};
  const uint8_t Return[] = {0x70, 0x47};
  // mov r1, r4, outside the block.
  const uint8_t Move[] = {0x21, 0x46};
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Thumb));
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Block, sizeof(Block), 0x1000, Insn), 2);
  EXPECT_EQ(thumbCondition(Dec, AddSp, 0x1002), ARMCC_EQ);
  EXPECT_EQ(thumbCondition(Dec, Pop, 0x1004), ARMCC_EQ);
  // A decode elsewhere leaves the block: it takes none of its conditions.
  EXPECT_EQ(thumbCondition(Dec, Move, 0x2000), ARMCC_AL);
  // The rest of the block keeps its conditions, decoded in any order.
  EXPECT_EQ(thumbCondition(Dec, Return, 0x100a), ARMCC_EQ);
  EXPECT_EQ(thumbCondition(Dec, AddSp, 0x1008), ARMCC_EQ);
  EXPECT_EQ(thumbCondition(Dec, Return, 0x100a), ARMCC_EQ);
  EXPECT_EQ(thumbCondition(Dec, Pop, 0x1004), ARMCC_EQ);
  EXPECT_EQ(thumbCondition(Dec, Move, 0x2000), ARMCC_AL);
  // Straight after the block's last instruction nothing is governed.
  ASSERT_EQ(Dec.decodeOne(Block, sizeof(Block), 0x1000, Insn), 2);
  for (const auto &[Bytes, Addr] :
       {std::pair<llvm::ArrayRef<uint8_t>, va_t>{AddSp, 0x1002},
        {Pop, 0x1004},
        {AddSp, 0x1008},
        {Return, 0x100a}})
    EXPECT_EQ(thumbCondition(Dec, Bytes, Addr), ARMCC_EQ);
  EXPECT_EQ(thumbCondition(Dec, Move, 0x100c), ARMCC_AL);
}

TEST(ARM32PredicatedStack, NestedThumbITFailsWithoutLeakingACondition) {
  const uint8_t Block[] = {
      0x08,
      0xbf, // it eq
      0x18,
      0xbf, // it ne, unpredictable in the first block
  };
  const uint8_t Return[] = {0x70, 0x47};
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Thumb));
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Block, sizeof(Block), 0x1000, Insn), 2);
  EXPECT_EQ(Dec.decodeOne(Block + 2, 2, 0x1002, Insn), 0);
  EXPECT_EQ(thumbCondition(Dec, Return, 0x2000), ARMCC_AL);
}

TEST(ARM32PredicatedStack, AThumbITDecodedInsideAnInstructionGovernsNothing) {
  // ldr.w r11, [r1, #0xf08], whose second halfword reads as `it eq`, and
  // mov r1, r4 after it.
  const uint8_t Load[] = {0xd1, 0xf8, 0x08, 0xbf};
  const uint8_t Move[] = {0x21, 0x46};
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Thumb));
  // A decode from inside the load takes its second halfword for an IT...
  thumbCondition(Dec, llvm::ArrayRef<uint8_t>(Load).drop_front(2), 0x3002);
  // ...but straight after the load as a whole, the move is governed by none.
  EXPECT_EQ(thumbCondition(Dec, Load, 0x3000), ARMCC_AL);
  EXPECT_EQ(thumbCondition(Dec, Move, 0x3004), ARMCC_AL);
  thumbCondition(Dec, Load, 0x3000);
  EXPECT_EQ(thumbCondition(Dec, Move, 0x3004), ARMCC_AL);
}

TEST(ARM32PredicatedStack, AThumbITInDataGovernsNoInstructionItOverlaps) {
  // Data that reads as `itt eq` and the first halfword of a 32-bit
  // instruction, then code: ldr.w r4, [r1, #0x621], whose second halfword
  // reads as mov r1, r4.
  const uint8_t Bytes[] = {0x04, 0xbf, 0xd1, 0xf8, 0xd1, 0xf8, 0x21, 0x46};
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Thumb));
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Bytes, sizeof(Bytes), 0x6000, Insn), 2);
  EXPECT_EQ(
      thumbCondition(Dec, llvm::ArrayRef<uint8_t>(Bytes).drop_front(4), 0x6004),
      ARMCC_AL);
  // The data's second instruction would start inside the load.
  EXPECT_EQ(
      thumbCondition(Dec, llvm::ArrayRef<uint8_t>(Bytes).drop_front(6), 0x6006),
      ARMCC_AL);
}

TEST(ARM32PredicatedStack, AnAddressTwoThumbITsClaimTakesNoCondition) {
  // itt eq; ldreq.w r11, [r1, #0xf18]; moveq r1, r4.  The load's second
  // halfword reads as `it ne`, which would govern the move too.  Which IT
  // governs it is not trusted to the order of the decodes: the move takes
  // no condition.
  const uint8_t Bytes[] = {0x04, 0xbf, 0xd1, 0xf8, 0x18, 0xbf, 0x21, 0x46};
  const uint8_t Move[] = {0x21, 0x46};
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::ARM, InstructionMode::Thumb));
  DecodedInsn Insn{};
  ASSERT_EQ(Dec.decodeOne(Bytes, sizeof(Bytes), 0x7000, Insn), 2);
  EXPECT_EQ(thumbCondition(Dec, Move, 0x2000), ARMCC_AL);
  ASSERT_EQ(Dec.decodeOne(Bytes + 4, sizeof(Bytes) - 4, 0x7004, Insn), 2);
  EXPECT_EQ(thumbCondition(Dec, Move, 0x2000), ARMCC_AL);
  EXPECT_EQ(thumbCondition(Dec, Move, 0x7006), ARMCC_AL);
}

/// The body of \p Name's definition in \p Source, or empty.
std::string definitionBody(const std::string &Source, const std::string &Name) {
  for (size_t At = Source.find(" " + Name + "("); At != std::string::npos;
       At = Source.find(" " + Name + "(", At + 1)) {
    const size_t LineEnd = Source.find('\n', At);
    if (LineEnd == std::string::npos || LineEnd == 0 ||
        Source[LineEnd - 1] != '{')
      continue;
    const size_t End = Source.find("\n}\n", LineEnd);
    return Source.substr(LineEnd,
                         End == std::string::npos ? End : End - LineEnd);
  }
  return {};
}

/// The count of parameters the definition of \p Name in \p Source takes,
/// or -1 where nothing defines it.
int parameterCount(const std::string &Source, const std::string &Name) {
  for (size_t At = Source.find(" " + Name + "("); At != std::string::npos;
       At = Source.find(" " + Name + "(", At + 1)) {
    const size_t LineEnd = Source.find('\n', At);
    if (LineEnd == std::string::npos || LineEnd == 0 ||
        Source[LineEnd - 1] != '{')
      continue;
    const size_t Open = At + Name.size() + 2;
    const std::string List = Source.substr(Open, Source.find(')', Open) - Open);
    if (List.empty() || List == "void")
      return 0;
    return 1 + static_cast<int>(std::count(List.begin(), List.end(), ','));
  }
  return -1;
}

TEST(ARM32PredicatedStack, PredicatedReturnsDecompileWithoutTraps) {
  auto ImageOrErr = loadBinary(std::filesystem::path(TEST_OBJ_DIR) /
                               "test_predicated_pop_arm.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const BinaryImage &Img = *ImageOrErr;
  const char *Functions[] = {
      "pred_return_arm",     "pred_single_arm",           "pred_return_thumb",
      "pred_it_split_thumb", "pred_it_skip_select_thumb", "aeabi_divmod_thumb",
      "aeabi_ulmod_thumb",   "aeabi_ulmod_stack_thumb",   "joined_srem_thumb",
      "joined_urem_thumb",   "joined_no_rem_thumb"};
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  for (const char *Name : Functions) {
    const Symbol *Sym = Img.findSymbol(Name);
    ASSERT_NE(Sym, nullptr) << Name;
    Opts.OnlyFunctionEntries.insert(Sym->Addr);
  }
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  // Each function returns a value on every path: the one each condition
  // selects.
  const std::pair<const char *, std::vector<const char *>> Results[] = {
      {"pred_return_arm", {"7", "+ 1"}},
      {"pred_single_arm", {"5", "9"}},
      {"pred_return_thumb", {"7", "+ 1"}},
      {"pred_it_split_thumb", {"5", "9", "+ 3"}},
      {"pred_it_skip_select_thumb", {"0xC"}}};
  for (const auto &[Name, Values] : Results) {
    SCOPED_TRACE(Name);
    EXPECT_NE(Source.find(std::string("int32_t ") + Name + "("),
              std::string::npos)
        << Source;
    const std::string Body = definitionBody(Source, Name);
    ASSERT_FALSE(Body.empty()) << Source;
    EXPECT_EQ(Body.find("__builtin_trap"), std::string::npos) << Body;
    for (const char *Value : Values)
      EXPECT_NE(Body.find(Value), std::string::npos) << Value << Body;
  }
  // The divmod helper takes its dividend and divisor alone, so the caller
  // passes on no R2 or R3 of its own, and the remainder in R1 is its
  // result's high half.
  const size_t Divmod = Source.find("aeabi_divmod_thumb(");
  ASSERT_NE(Divmod, std::string::npos) << Source;
  const std::string Heading =
      Source.substr(Divmod, Source.find(')', Divmod) - Divmod);
  EXPECT_EQ(Heading.find("arg2"), std::string::npos) << Heading;
  const std::string DivmodBody = definitionBody(Source, "aeabi_divmod_thumb");
  const size_t Call = DivmodBody.find("__aeabi_uidivmod(");
  ASSERT_NE(Call, std::string::npos) << DivmodBody;
  EXPECT_EQ(DivmodBody.substr(Call, DivmodBody.find(')', Call) - Call),
            "__aeabi_uidivmod(arg0, arg1")
      << DivmodBody;
  EXPECT_NE(DivmodBody.find(">> 32"), std::string::npos) << DivmodBody;
  EXPECT_EQ(DivmodBody.find("__builtin_trap"), std::string::npos) << DivmodBody;
  for (const char *Name : {"joined_srem_thumb", "joined_urem_thumb"}) {
    SCOPED_TRACE(Name);
    const std::string Joined = definitionBody(Source, Name);
    ASSERT_FALSE(Joined.empty());
    EXPECT_NE(Joined.find(">> 32"), std::string::npos) << Joined;
    EXPECT_NE(Joined.find("7"), std::string::npos) << Joined;
    EXPECT_EQ(Joined.find("__builtin_trap"), std::string::npos) << Joined;
  }
  // The quotient-only helper supplies no R1 on the call edge.
  const std::string Missing = definitionBody(Source, "joined_no_rem_thumb");
  ASSERT_FALSE(Missing.empty());
  EXPECT_NE(Missing.find("__builtin_trap"), std::string::npos) << Missing;
  // The 64-bit divmod helper takes four words, whatever the caller stored
  // on its stack, and leaves the remainder in R3:R2: the dividend less the
  // quotient times the divisor.
  for (const char *Name : {"aeabi_ulmod_thumb", "aeabi_ulmod_stack_thumb"}) {
    SCOPED_TRACE(Name);
    const std::string UlmodBody = definitionBody(Source, Name);
    ASSERT_FALSE(UlmodBody.empty()) << Source;
    EXPECT_EQ(UlmodBody.find("__builtin_trap"), std::string::npos) << UlmodBody;
    const size_t UlCall = UlmodBody.find("__aeabi_uldivmod(");
    ASSERT_NE(UlCall, std::string::npos) << UlmodBody;
    const std::string UlArgs =
        UlmodBody.substr(UlCall, UlmodBody.find(')', UlCall) - UlCall);
    EXPECT_EQ(std::count(UlArgs.begin(), UlArgs.end(), ','), 3) << UlmodBody;
    EXPECT_NE(UlmodBody.find(" * "), std::string::npos) << UlmodBody;
    EXPECT_NE(UlmodBody.find(" - "), std::string::npos) << UlmodBody;
  }
  // R3, which only a skipped way would have kept, is never read.
  const std::string Body = definitionBody(Source, "pred_it_skip_select_thumb");
  EXPECT_EQ(Body.find("arg2"), std::string::npos) << Body;
  EXPECT_EQ(Body.find("arg3"), std::string::npos) << Body;
}

// What a Thumb IT block's skipped way leaves in a register is no argument
// where nothing reads it there: `itt ne; ldrbne r3, [r1, #5]; tstne r3,
// #0x18` tests r3 only where it loaded it, and `ite ne; ldrne r3, [r1,
// #12]; addeq r3, r0, #12` selects r0 + 12 where the load is skipped, also
// round a loop and on another way to the exit.
TEST(ARM32PredicatedStack, AnITBlockSkippedWayTakesNoArgument) {
  auto ImageOrErr = loadBinary(std::filesystem::path(TEST_OBJ_DIR) /
                               "test_predicated_pop_arm.o");
  ASSERT_TRUE(static_cast<bool>(ImageOrErr))
      << llvm::toString(ImageOrErr.takeError());
  const BinaryImage &Img = *ImageOrErr;
  const std::pair<const char *, int> Expected[] = {
      {"it_skip_test_thumb", 1},
      {"it_skip_test_caller_thumb", 1},
      {"it_skip_loop_thumb", 1},
      {"it_skip_exit_thumb", 2},
      {"ite_load_select_thumb", 2},
      {"ite_tail_unread_thumb", 3},
      {"ite_tail_read_thumb", 4},
      {"ite_tail_unknown_thumb", 4},
      {"tail_overwrites_thumb", 3},
      {"tail_reads_thumb", 4},
      // Where the load is skipped the caller's r3 is returned.
      {"it_skip_keeps_r3_thumb", 4}};
  llvm::LLVMContext Ctx;
  PipelineOptions Opts;
  Opts.EmitDumpOutput = false;
  for (const auto &[Name, Count] : Expected) {
    const Symbol *Sym = Img.findSymbol(Name);
    ASSERT_NE(Sym, nullptr) << Name;
    Opts.OnlyFunctionEntries.insert(Sym->Addr);
  }
  const PipelineResult Result = Pipeline().run(Img, Ctx, Opts);
  ASSERT_TRUE(Result.Success) << Result.Error;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, OS, Options));
  for (const auto &[Name, Count] : Expected)
    EXPECT_EQ(parameterCount(Source, Name), Count) << Name << "\n" << Source;

  // A selection may leave out the tail target. It must see the same
  // evidence as the whole run without emitting the target's body.
  for (const auto &[Name, Count] : Expected) {
    if (!llvm::StringRef(Name).starts_with("ite_tail_"))
      continue;
    SCOPED_TRACE(Name);
    Opts.OnlyFunctionEntries = {Img.findSymbol(Name)->Addr};
    llvm::LLVMContext SingleCtx;
    const PipelineResult Single = Pipeline().run(Img, SingleCtx, Opts);
    ASSERT_TRUE(Single.Success) << Single.Error;
    ASSERT_EQ(Single.MedFuncs.size(), 1u);
    EXPECT_EQ(Single.MedFuncs.front().Params.size(),
              static_cast<size_t>(Count));
  }
}

} // namespace
