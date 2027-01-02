//===- HighFrameStoreForwardingTests.cpp - Frame value semantics ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check frame load forwarding across widths, effects and source boundaries.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/high/structure/HighSourceRegions.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/HighSourceMap.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"

#include <gtest/gtest.h>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace neverd {
void forwardPrivateFrameLoads(HighFunc &Function, Arch Architecture);
void elimUnreadPrivateFrameStores(HighFunc &Function, Arch Architecture);
bool forwardPrivateFrameLoads(HighFunc &Function, Arch Architecture,
                              bool AcrossJoins);
bool forwardBoundPrivateFrameCopies(HighFunc &Function, Arch Architecture);
void simplifyExprSemantics(std::vector<HighStmt> &Statements);
void structureIfElse(HighFunc &, int, const MedFunc *);
bool simplifyAllExprs(std::vector<HighStmt> &Statements);
} // namespace neverd

namespace {
using namespace neverd;

constexpr Arch Architectures[] = {Arch::X86, Arch::X64, Arch::ARM,
                                  Arch::AArch64};

ExprPtr parameter(unsigned Index, TypeRef Type, Arch Architecture) {
  MedVar Variable;
  Variable.Kind = MedVar::Param;
  Variable.Id = Index;
  Variable.Size = Type->Size;
  Variable.TheArch = Architecture;
  return HighExpr::makeVar(Variable, Type);
}

ExprPtr temporary(unsigned Index, TypeRef Type, Arch Architecture) {
  auto Result = parameter(Index, Type, Architecture);
  Result->Var.Kind = MedVar::Temp;
  return Result;
}

ExprPtr entryStackPointer(Arch Architecture) {
  const auto &Target = getTargetRegInfo(Architecture);
  auto Result = temporary(
      900, NdType::makeInt(Target.addressRegisterBytes(), false), Architecture);
  Result->Var.Kind = MedVar::Reg;
  Result->Var.RegOff = Target.StackPointer;
  return Result;
}

ExprPtr frameSlot(Arch Architecture, uint64_t Distance = 16) {
  return HighExpr::makeBinop(
      NdOp::INT_SUB, entryStackPointer(Architecture),
      HighExpr::makeConst(
          Distance, getTargetRegInfo(Architecture).addressRegisterBytes()));
}

HighStmt store(ExprPtr Address, ExprPtr Value) {
  HighStmt Result;
  Result.Kind = StmtKind::Store;
  Result.StoreAddr = std::move(Address);
  Result.StoreVal = std::move(Value);
  return Result;
}

HighStmt assign(ExprPtr Destination, ExprPtr Value) {
  HighStmt Result;
  Result.Kind = StmtKind::Assign;
  Result.Dst = std::move(Destination);
  Result.Val = std::move(Value);
  return Result;
}

HighStmt returning(ExprPtr Value) {
  HighStmt Result;
  Result.Kind = StmtKind::Return;
  Result.RetVal = std::move(Value);
  return Result;
}

HighFunc roundTrip(Arch Architecture, TypeRef Type) {
  HighFunc Result;
  Result.Name = "frame_round_trip";
  Result.FrameSize = 64;
  Result.ReturnType = Type;
  Result.Params = {{"arg0", Type}};
  Result.Body = {
      store(frameSlot(Architecture), parameter(0, Type, Architecture)),
      returning(HighExpr::makeLoad(frameSlot(Architecture), Type))};
  return Result;
}

bool hasLoad(const ExprPtr &Root) {
  std::vector<ExprPtr> Pending{Root};
  std::unordered_set<const HighExpr *> Seen;
  while (!Pending.empty()) {
    auto Expression = Pending.back();
    Pending.pop_back();
    if (!Expression || !Seen.insert(Expression.get()).second)
      continue;
    if (Expression->Kind == ExprKind::Load)
      return true;
    Expression->forEachChildExpr(
        [&](const ExprPtr &Child) { Pending.push_back(Child); });
  }
  return false;
}

void compileAndRun(const std::string &Source) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  const auto Program = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(bool(Program)) << "clang is required for emitted C execution";
  const std::string Compiler = *Program;
#endif
  llvm::SmallString<128> SourcePath, BinaryPath, ErrorPath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-frame-value", "c",
                                                  SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-frame-value", "exe",
                                                  BinaryPath));
  llvm::FileRemover RemoveBinary(BinaryPath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-frame-value", "err",
                                                  ErrorPath));
  llvm::FileRemover RemoveError(ErrorPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream Out(SourcePath, EC);
    ASSERT_FALSE(EC);
    Out << Source;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  for (const char *Optimization : {"-O0", "-O2"}) {
    const llvm::SmallVector<llvm::StringRef, 12> Arguments{
        Compiler,
        "-std=c11",
        Optimization,
        "-fsanitize=undefined",
        "-fsanitize-trap=undefined",
        "-Werror=uninitialized",
        "-Werror=return-type",
        SourcePath,
        "-o",
        BinaryPath};
    std::string Error;
    int Result = llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt,
                                           Redirects, 30, 0, &Error);
    auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
    ASSERT_EQ(Result, 0) << Error
                         << (Errors ? (*Errors)->getBuffer().str() : "") << '\n'
                         << Source;
    Result = llvm::sys::ExecuteAndWait(BinaryPath, {BinaryPath}, std::nullopt,
                                       Redirects, 30, 0, &Error);
    ASSERT_EQ(Result, 0) << Error << '\n' << Source;
  }
}

TEST(HighFrameStoreForwarding, MaskedWalkKeepsItsOriginalParameter) {
  constexpr auto A = Arch::ARM;
  const auto U = NdType::makeInt(4, false);
  enum Case {
    Plain,
    Mask,
    PartialStore,
    BeforeSave,
    Entry,
    Assigned,
    AddressTaken,
    ReadsByte,
    Observed,
    Atomic,
    ChangesStack,
    UnknownCall,
    MayWrite,
    StackArgument,
    Escaped,
    SharedRead
  };
  for (int I = Plain; I <= SharedRead; ++I) {
    const auto Mode = static_cast<Case>(I);
    SCOPED_TRACE(I);
    auto F = roundTrip(A, U);
    F.Params[0].RegOff = 0;
    if (Mode == StackArgument)
      F.Params[0].RegOff = kNoParamReg;
    auto Arg = parameter(0, U, A);
    auto Load = HighExpr::makeLoad(
        frameSlot(A), Mode == ReadsByte ? NdType::makeInt(1, false) : U);
    Load->SourceObservedLoad = Mode == Observed;
    if (Mode == Atomic)
      Load->MemoryOrdering = NdMemoryOrdering::Acquire;
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Load,
                                    HighExpr::makeConst(0, Load->Type->Size));
    HighStmt Stop;
    Stop.Kind = StmtKind::Break;
    Loop.Body.push_back(Stop);
    auto Save = store(frameSlot(A), Arg);
    HighStmt Effect;
    Effect.Kind = StmtKind::Call;
    auto Field = ArmMProfileRegister | ArmMProfileNzcvq |
                 (Mode == ChangesStack ? 8 : 0x11);
    Effect.CallExpr = HighExpr::makeCall(
        "", 0, {HighExpr::makeConst(Field, 4), HighExpr::makeConst(0, 4)});
    Effect.CallExpr->IntrinsicId = Intrinsic::ArmMsr;
    if (Mode == UnknownCall)
      Effect.CallExpr = HighExpr::makeCall("update", 0, {});
    F.Body = {Save};
    if (Mode != Plain)
      F.Body.push_back(Effect);
    if (Mode == PartialStore)
      F.Body.push_back(store(frameSlot(A, 13), HighExpr::makeConst(1, 1)));
    if (Mode == BeforeSave)
      F.Body.insert(F.Body.begin(), assign(temporary(1, U, A), Load));
    if (Mode == Entry) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = Loop.Addr = 0x1234;
      F.Body.insert(F.Body.begin(), Jump);
    }
    if (Mode == Assigned)
      F.Body.push_back(assign(Arg, HighExpr::makeConst(2, 4)));
    if (Mode == AddressTaken)
      F.Body.push_back(store(frameSlot(A, 8), frameSlot(A)));
    if (Mode == MayWrite)
      F.Body.push_back(store(Arg, HighExpr::makeConst(0, 4)));
    if (Mode == SharedRead) {
      auto Copy = assign(temporary(2, U, A), HighExpr::makeConst(1, 4));
      Copy.IsPhiCopy = true;
      F.Body.push_back(Copy);
    }
    F.Body.push_back(Loop);
    F.Body.push_back(
        returning(Mode == SharedRead ? Load : HighExpr::makeConst(0, 4)));
    if (Mode == Escaped)
      F.Body.back().RetVal = Load->Operands.front();
    forwardPrivateFrameLoads(F, A);
    const auto &Cond = F.Body[F.Body.size() - 2].Cond;
    EXPECT_EQ(hasLoad(Cond),
              Mode != Plain && Mode != Mask && Mode != SharedRead);
    if (Mode == SharedRead)
      EXPECT_FALSE(hasLoad(F.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, ForwardsExactIntegerReadsAcrossArchitectures) {
  for (Arch Architecture : Architectures)
    for (uint16_t Bytes : {1, 2, 4, 8})
      for (bool Signed : {false, true}) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(Bytes);
        SCOPED_TRACE(Signed);
        auto Function = roundTrip(Architecture, NdType::makeInt(Bytes, Signed));
        forwardPrivateFrameLoads(Function, Architecture);
        EXPECT_FALSE(hasLoad(Function.Body.back().RetVal));
        ASSERT_TRUE(Function.Body.back().RetVal->Type);
        EXPECT_EQ(Function.Body.back().RetVal->Type->Size, Bytes);
        EXPECT_EQ(Function.Body.back().RetVal->Type->IsSigned, Signed);
      }
}

TEST(HighFrameStoreForwarding, RetainsTheHomeOfSuccessiveInPlaceUpdates) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  const auto Make = [&](bool SameInstruction, bool SameHome) {
    auto F = roundTrip(A, T);
    F.Body.pop_back();
    for (int I = 0; I < 2; ++I) {
      const auto Old = temporary(I, T, A);
      auto Read = assign(Old, HighExpr::makeLoad(frameSlot(A), T));
      Read.Addr = 0x1000 + 8 * I;
      auto Add = HighExpr::makeBinop(NdOp::INT_ADD, Old,
                                     HighExpr::makeConst(I + 2, 8));
      Add->Type = T;
      auto Write = store(frameSlot(A, SameHome ? 16 : 24), Add);
      Write.Addr = Read.Addr + (SameInstruction ? 0 : 4);
      F.Body.push_back(Read);
      F.Body.push_back(Write);
    }
    F.Body.push_back(returning(HighExpr::makeLoad(frameSlot(A), T)));
    return F;
  };
  auto F = Make(true, true);
  F.Body.front().StoreVal = HighExpr::makeConst(0, 8);
  for (int Pass = 0; Pass < 2; ++Pass) {
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body.front().Kind, StmtKind::Store);
    EXPECT_TRUE(hasLoad(F.Body[1].Val));
    EXPECT_TRUE(hasLoad(F.Body[3].Val));
    EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
  }
  // An already named parameter can supply the first read. The second
  // update and final read still belong to the accumulated value.
  auto FromArgument = Make(true, true);
  forwardPrivateFrameLoads(FromArgument, A);
  EXPECT_TRUE(hasLoad(FromArgument.Body[3].Val));
  EXPECT_TRUE(hasLoad(FromArgument.Body.back().RetVal));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = A;
  ASSERT_TRUE(HighCEmitter().emit({FromArgument}, Out, Options));
  compileAndRun(Source + R"(
int main(void) {
    return frame_round_trip(3) != 8 || frame_round_trip(UINT64_MAX) != 4;
}
)");
  auto Dynamic = Make(true, true);
  for (int I : {2, 4})
    Dynamic.Body[I].StoreVal->Operands[1] = parameter(0, T, A);
  auto Reverse = Make(true, true);
  for (int I : {2, 4}) {
    auto &Value = Reverse.Body[I].StoreVal;
    Value->Op = NdOp::INT_SUB;
    std::swap(Value->Operands[0], Value->Operands[1]);
  }
  for (auto G : {Make(false, true), Make(true, false), Dynamic, Reverse}) {
    forwardPrivateFrameLoads(G, A);
    EXPECT_FALSE(hasLoad(G.Body[1].Val));
    EXPECT_FALSE(hasLoad(G.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding,
     FrameAliasesUseAddressWidthRatherThanPointerWidth) {
  for (const Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64,
                       Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64,
                       Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto &TRI = getTargetRegInfo(A);
    const auto ValueType = NdType::makeInt(TRI.PointerSize, false);
    const auto AddressType = NdType::makeInt(TRI.addressRegisterBytes(), false);
    auto F = roundTrip(A, ValueType);
    auto Alias = temporary(12, AddressType, A);
    F.Body[0].StoreAddr = Alias;
    F.Body[1].RetVal->Operands[0] = Alias;
    F.Body.insert(F.Body.begin(), assign(Alias, frameSlot(A)));
    forwardPrivateFrameLoads(F, A);
    EXPECT_FALSE(hasLoad(F.Body.back().RetVal));
    ASSERT_TRUE(F.Body.back().RetVal->Type);
    EXPECT_EQ(F.Body.back().RetVal->Type->Size, TRI.PointerSize);
    auto Unread = roundTrip(A, ValueType);
    Unread.Body[0].StoreAddr = Alias;
    Unread.Body[1].RetVal = parameter(0, ValueType, A);
    Unread.Body.insert(Unread.Body.begin(), assign(Alias, frameSlot(A)));
    elimUnreadPrivateFrameStores(Unread, A);
    EXPECT_TRUE(llvm::none_of(Unread.Body, [](const HighStmt &S) {
      return S.Kind == StmtKind::Store;
    }));
  }
}

TEST(HighFrameStoreForwarding,
     AddressWidthAliasesRetainCapturedWritebackProofs) {
  for (const Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64,
                       Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64,
                       Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto &TRI = getTargetRegInfo(A);
    const auto ValueType = NdType::makeInt(TRI.PointerSize, false);
    const auto AddressType = NdType::makeInt(TRI.addressRegisterBytes(), false);
    for (bool Changed : {false, true}) {
      SCOPED_TRACE(Changed);
      auto F = roundTrip(A, ValueType);
      auto Alias = temporary(12, AddressType, A);
      auto Saved = temporary(13, ValueType, A);
      HighStmt Branch;
      Branch.Kind = StmtKind::If;
      Branch.Cond = parameter(0, ValueType, A);
      if (Changed)
        Branch.Body.push_back(assign(Alias, frameSlot(A, 32)));
      Branch.Body.push_back(store(Alias, Saved));
      F.Body = {assign(Alias, frameSlot(A)),
                assign(Saved, HighExpr::makeLoad(Alias, ValueType)), Branch,
                returning(parameter(0, ValueType, A))};
      forwardPrivateFrameLoads(F, A);
      EXPECT_TRUE(hasLoad(F.Body[1].Val));
      EXPECT_EQ(F.Body[2].Body.back().Kind,
                Changed ? StmtKind::Store : StmtKind::Block);
    }
  }
}

TEST(HighFrameStoreForwarding, AcceptsCommutedFrameAdditionOnly) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto Bytes = getTargetRegInfo(Architecture).PointerSize;
    const auto NegativeOffset =
        Bytes == 4 ? uint64_t(uint32_t(-16)) : uint64_t(int64_t(-16));
    const auto Commuted = [&] {
      return HighExpr::makeBinop(NdOp::INT_ADD,
                                 HighExpr::makeConst(NegativeOffset, Bytes),
                                 entryStackPointer(Architecture));
    };
    for (bool CommutedStore : {false, true}) {
      auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
      if (CommutedStore)
        Function.Body.front().StoreAddr = Commuted();
      else
        Function.Body.back().RetVal->Operands[0] = Commuted();
      forwardPrivateFrameLoads(Function, Architecture);
      EXPECT_FALSE(hasLoad(Function.Body.back().RetVal));
    }
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    Function.Body.back().RetVal->Operands[0] =
        HighExpr::makeBinop(NdOp::INT_SUB, HighExpr::makeConst(16, Bytes),
                            entryStackPointer(Architecture));
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, EmptyDeadStoreAnchorsPreservePrivateFacts) {
  for (Arch Architecture : Architectures)
    for (unsigned Variant = 0; Variant != 3; ++Variant) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Variant);
      auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
      HighStmt Anchor;
      Anchor.Kind = StmtKind::Block;
      Anchor.Addr = 0x401004;
      if (Variant == 1)
        Anchor.Body.push_back(
            store(frameSlot(Architecture), HighExpr::makeConst(7, 4)));
      else if (Variant == 2)
        Anchor.Val = HighExpr::makeConst(7, 4);
      Function.Body.insert(Function.Body.begin() + 1, Anchor);
      forwardPrivateFrameLoads(Function, Architecture);
      EXPECT_EQ(hasLoad(Function.Body.back().RetVal), Variant != 0);
      EXPECT_EQ(Function.Body[1].Kind, StmtKind::Block);
      EXPECT_EQ(Function.Body[1].Addr, 0x401004U);
    }
}

TEST(HighFrameStoreForwarding, PreservesFloatingOperatorsAroundIntegerReads) {
  for (Arch Architecture : Architectures)
    for (bool FusedMultiplyAdd : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(FusedMultiplyAdd);
      const auto Integer = NdType::makeInt(8, false);
      const auto Floating = NdType::makeFloat(8);
      HighFunc Function;
      Function.Name = "stored_floating_bits";
      Function.FrameSize = 64;
      Function.ReturnType = Floating;
      std::vector<ExprPtr> Values;
      for (unsigned Index = 0; Index != (FusedMultiplyAdd ? 3u : 1u); ++Index) {
        const auto Address = frameSlot(Architecture, 16 + 8 * Index);
        Function.Params.push_back({"arg" + std::to_string(Index), Integer});
        Function.Body.push_back(
            store(Address, parameter(Index, Integer, Architecture)));
        Values.push_back(HighExpr::makeBitCast(
            HighExpr::makeLoad(Address, Integer), Floating));
      }
      ExprPtr Result = Values[0];
      if (FusedMultiplyAdd) {
        Result = std::make_shared<HighExpr>();
        Result->Kind = ExprKind::BinOp;
        Result->Op = NdOp::FLOAT_FMA;
        Result->Type = Floating;
        Result->Operands = Values;
      }
      Function.Body.push_back(returning(Result));
      forwardPrivateFrameLoads(Function, Architecture);
      const auto &After = Function.Body.back().RetVal;
      ASSERT_TRUE(After);
      EXPECT_FALSE(hasLoad(After));
      EXPECT_EQ(After->Type, Floating);
      if (FusedMultiplyAdd) {
        EXPECT_EQ(After->Kind, ExprKind::BinOp);
        EXPECT_EQ(After->Op, NdOp::FLOAT_FMA);
        ASSERT_EQ(After->Operands.size(), 3u);
        for (const auto &Operand : After->Operands) {
          EXPECT_EQ(Operand->Kind, ExprKind::BitCast);
          EXPECT_EQ(Operand->Type, Floating);
        }
      } else {
        EXPECT_EQ(After->Kind, ExprKind::BitCast);
      }
    }
}

TEST(HighFrameStoreForwarding, RejectsMalformedOpaqueOperatorArities) {
  for (Arch Architecture : Architectures)
    for (unsigned Operands : {2u, 4u}) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Operands);
      const auto Integer = NdType::makeInt(8, false);
      const auto Floating = NdType::makeFloat(8);
      auto Function = roundTrip(Architecture, Integer);
      auto Invalid = std::make_shared<HighExpr>();
      Invalid->Kind = ExprKind::BinOp;
      Invalid->Op = NdOp::FLOAT_FMA;
      Invalid->Type = Floating;
      for (unsigned Index = 0; Index != Operands; ++Index)
        Invalid->Operands.push_back(HighExpr::makeBitCast(
            HighExpr::makeLoad(frameSlot(Architecture), Integer), Floating));
      Function.ReturnType = Floating;
      Function.Body.back().RetVal = Invalid;
      forwardPrivateFrameLoads(Function, Architecture);
      EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
    }
}

HighFunc frameAliasesAcrossLoop(Arch Architecture) {
  const auto Type = NdType::makeInt(4, false);
  auto F = roundTrip(Architecture, Type);
  const auto PointerType =
      NdType::makeInt(getTargetRegInfo(Architecture).PointerSize, false);
  auto First = temporary(20, PointerType, Architecture);
  auto Second = temporary(21, PointerType, Architecture);
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x1000;
  HighStmt Effect;
  Effect.Kind = StmtKind::While;
  Effect.Cond = parameter(0, Type, Architecture);
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall("effect", 0x2000, {});
  Effect.Body = {Call};
  HighStmt Consume;
  Consume.Kind = StmtKind::Call;
  Consume.CallExpr =
      HighExpr::makeCall("consume", 0x3000, {HighExpr::makeLoad(Second, Type)});
  F.Body = {Anchor,
            assign(First, frameSlot(Architecture)),
            Anchor,
            assign(Second, HighExpr::makeBinop(
                               NdOp::INT_SUB, First,
                               HighExpr::makeConst(8, PointerType->Size))),
            Anchor,
            Effect,
            store(Second, parameter(0, Type, Architecture)),
            Consume,
            returning(HighExpr::makeLoad(Second, Type))};
  return F;
}

TEST(HighFrameStoreForwarding, EmptyAnchorsKeepEntryAliasesAcrossLoops) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto F = frameAliasesAcrossLoop(Architecture);
    const auto OriginalCall = F.Body[7].CallExpr;
    forwardPrivateFrameLoads(F, Architecture);
    EXPECT_FALSE(hasLoad(F.Body[7].CallExpr->Operands[0]));
    // An ordinary call still kills stored bytes; only the immutable frame
    // address remains known in the next region.
    EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
    EXPECT_TRUE(hasLoad(OriginalCall->Operands[0]));
    EXPECT_EQ(F.Body[5].Body[0].CallExpr->CallTarget, "effect");
    for (unsigned I : {0u, 2u, 4u}) {
      EXPECT_EQ(F.Body[I].Kind, StmtKind::Block);
      EXPECT_EQ(F.Body[I].Addr, 0x1000u);
    }
  }
}

TEST(HighFrameStoreForwarding,
     EffectfulAnchorsKeepEffectsAndCannotHideSkippedDefinitions) {
  for (Arch Architecture : Architectures)
    for (unsigned Mutation = 0; Mutation < 5; ++Mutation) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Mutation);
      auto F = frameAliasesAcrossLoop(Architecture);
      if (Mutation == 0)
        F.Body[0].Val = HighExpr::makeCall("observe", 0x4000, {});
      if (Mutation == 1) {
        HighStmt Jump;
        Jump.Kind = StmtKind::Goto;
        Jump.GotoTarget = F.Body[6].Addr = 0x5000;
        F.Body[0].Body = {Jump};
      }
      if (Mutation == 2)
        F.Body[0].MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      if (Mutation == 3)
        F.Body.push_back(F.Body[1]);
      if (Mutation == 4) {
        F.Body[0].Kind = StmtKind::Goto;
        F.Body[0].GotoTarget = 0x5000;
        F.Body[6].Addr = 0x5000;
      }
      forwardPrivateFrameLoads(F, Architecture);
      // Later executed assignments can establish local addresses after an
      // effect. A jump that skips them, or a second write, cannot.
      EXPECT_EQ(hasLoad(F.Body[7].CallExpr->Operands[0]),
                Mutation == 1 || Mutation >= 3);
      if (Mutation == 0)
        ASSERT_TRUE(F.Body[0].Val);
      if (Mutation == 1)
        ASSERT_FALSE(F.Body[0].Body.empty());
      if (Mutation == 2)
        EXPECT_EQ(F.Body[0].MemoryOrdering,
                  NdMemoryOrdering::SequentiallyConsistent);
    }
}

HighFunc scopedFrameAlias(Arch A, bool Indirect) {
  const auto T = NdType::makeInt(4, false);
  const auto P = NdType::makeInt(getTargetRegInfo(A).PointerSize, false);
  auto F = roundTrip(A, T);
  auto Outer = temporary(20, P, A);
  auto Inner = temporary(21, P, A);
  HighStmt Barrier, Effect;
  Effect.Kind = StmtKind::Call;
  Effect.CallExpr = HighExpr::makeCall("effect", 0x2000, {});
  if (Indirect) {
    Barrier = Effect;
    Barrier.CallExpr->IndirectTarget = HighExpr::makeConst(0x2000, P->Size);
  } else {
    Barrier.Kind = StmtKind::If;
    Barrier.Cond = parameter(0, T, A);
    Barrier.Body = {Effect};
  }
  HighStmt Consume;
  Consume.Kind = StmtKind::Call;
  Consume.CallExpr =
      HighExpr::makeCall("consume", 0x3000, {HighExpr::makeLoad(Inner, T)});
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Cond = parameter(0, T, A);
  Loop.Body = {
      assign(Inner, HighExpr::makeBinop(NdOp::INT_SUB, Outer,
                                        HighExpr::makeConst(8, P->Size))),
      Barrier, store(Inner, parameter(0, T, A)), Consume,
      assign(temporary(30, T, A), HighExpr::makeLoad(Inner, T))};
  F.Body = {assign(Outer, frameSlot(A)), Loop, returning(parameter(0, T, A))};
  return F;
}

TEST(HighFrameStoreForwarding, ScopedAddressesSurviveCallsAndInnerBranches) {
  for (Arch A : Architectures)
    for (bool Indirect : {false, true}) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(Indirect);
      auto F = scopedFrameAlias(A, Indirect);
      forwardPrivateFrameLoads(F, A);
      const auto &Body = F.Body[1].Body;
      EXPECT_FALSE(hasLoad(Body[3].CallExpr->Operands[0]));
      EXPECT_TRUE(hasLoad(Body[4].Val));
      EXPECT_EQ(Body[1].Kind, Indirect ? StmtKind::Call : StmtKind::If);
    }
}

TEST(HighFrameStoreForwarding,
     ScopedAddressesRequireDominanceAndNoOtherWrites) {
  for (Arch A : Architectures)
    for (unsigned Mutation = 0; Mutation < 4; ++Mutation) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(Mutation);
      auto F = scopedFrameAlias(A, true);
      auto &Body = F.Body[1].Body;
      if (Mutation == 0)
        Body.push_back(Body[0]);
      if (Mutation == 1) {
        auto Address = std::make_shared<HighExpr>();
        Address->Kind = ExprKind::Addr;
        Address->Type = Body[0].Dst->Type;
        Address->Operands = {Body[0].Dst};
        Body[1].CallExpr->Operands = {Address};
      }
      if (Mutation == 2) {
        HighStmt Jump;
        Jump.Kind = StmtKind::Goto;
        Jump.GotoTarget = Body[2].Addr = 0x5000;
        F.Body.insert(F.Body.begin(), Jump);
      }
      if (Mutation == 3)
        Body[1].CallExpr->IntrinsicOutputs = {Body[0].Dst->Var};
      forwardPrivateFrameLoads(F, A);
      const auto &Result = F.Body[Mutation == 2 ? 2 : 1].Body;
      EXPECT_TRUE(hasLoad(Result[3].CallExpr->Operands[0]));
    }
}

TEST(HighFrameStoreForwarding,
     NestedLabelsEndScopedAddressesAfterTheirStatement) {
  // A jump to a label inside a later compound statement skips the scoped
  // definition before that statement. Control falls out of it to the store,
  // so the address is unknown there too.
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    auto F = scopedFrameAlias(A, false);
    HighStmt Jump;
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = F.Body[1].Body[1].Body[0].Addr = 0x5000;
    F.Body.insert(F.Body.begin(), Jump);
    forwardPrivateFrameLoads(F, A);
    const auto &Result = F.Body[2].Body;
    EXPECT_TRUE(hasLoad(Result[3].CallExpr->Operands[0]));
    EXPECT_TRUE(hasLoad(Result[4].Val));
  }
  // Without the jump the same nested statement keeps the scoped address.
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    auto F = scopedFrameAlias(A, false);
    forwardPrivateFrameLoads(F, A);
    EXPECT_FALSE(hasLoad(F.Body[1].Body[3].CallExpr->Operands[0]));
  }
}

TEST(HighFrameStoreForwarding, ValidSelectsKeepPrecedingFrameFacts) {
  for (Arch A : Architectures) {
    SCOPED_TRACE(static_cast<int>(A));
    auto F = scopedFrameAlias(A, true);
    auto &Body = F.Body[1].Body;
    const auto T = F.ReturnType;
    auto Choice = std::make_shared<HighExpr>();
    Choice->Kind = ExprKind::BinOp;
    Choice->Op = NdOp::SELECT;
    Choice->Type = T;
    Choice->Operands = {parameter(0, T, A), HighExpr::makeConst(17, 4),
                        HighExpr::makeConst(31, 4)};
    Body.insert(Body.begin() + 3, assign(temporary(32, T, A), Choice));
    forwardPrivateFrameLoads(F, A);
    EXPECT_FALSE(hasLoad(Body[4].CallExpr->Operands[0]));
    EXPECT_TRUE(hasLoad(Body[5].Val));
    EXPECT_EQ(Body[3].Val, Choice);
  }
}

TEST(HighFrameStoreForwarding, MalformedOrEffectfulSelectsRemainBoundaries) {
  for (Arch A : Architectures)
    for (unsigned Mutation = 0; Mutation < 3; ++Mutation) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(Mutation);
      auto F = scopedFrameAlias(A, true);
      auto &Body = F.Body[1].Body;
      const auto T = F.ReturnType;
      auto Choice = std::make_shared<HighExpr>();
      Choice->Kind = ExprKind::BinOp;
      Choice->Op = NdOp::SELECT;
      Choice->Type = T;
      Choice->Operands = {parameter(0, T, A), HighExpr::makeConst(17, 4),
                          HighExpr::makeConst(31, 4)};
      if (Mutation == 0)
        Choice->Operands.pop_back();
      if (Mutation == 1)
        Choice->Operands.push_back(HighExpr::makeConst(7, 4));
      if (Mutation == 2)
        Choice->Operands[1] = HighExpr::makeCall("mutate", 0x4000, {});
      Body.insert(Body.begin() + 3, assign(temporary(32, T, A), Choice));
      forwardPrivateFrameLoads(F, A);
      EXPECT_TRUE(hasLoad(Body[4].CallExpr->Operands[0]));
      EXPECT_EQ(Body[3].Val, Choice);
    }
}

TEST(HighFrameStoreForwarding, ScopedAddressLoopsExecuteWithCallWrites) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(4, false);
  std::string Source;
  for (bool After : {false, true}) {
    auto F = scopedFrameAlias(A, false);
    F.Name = After ? "after_alias_loop" : "before_alias_loop";
    F.Params.push_back({"arg1", T});
    auto Counter = temporary(31, T, A);
    auto Observed = temporary(30, T, A);
    auto &Loop = F.Body[1];
    Loop.Cond = Counter;
    Loop.Body[1].Cond = HighExpr::makeBinop(NdOp::INT_AND, parameter(0, T, A),
                                            HighExpr::makeConst(1, 4));
    Loop.Body[3].CallExpr->Operands.push_back(Loop.Body[0].Dst);
    auto Mask = temporary(32, T, A);
    auto Choice = std::make_shared<HighExpr>();
    Choice->Kind = ExprKind::BinOp;
    Choice->Op = NdOp::SELECT;
    Choice->Type = T;
    Choice->Operands = {Loop.Body[1].Cond, HighExpr::makeConst(0xa5a5a5a5, 4),
                        HighExpr::makeConst(0x5a5a5a5a, 4)};
    Loop.Body[3].CallExpr->Operands.push_back(Mask);
    Loop.Body.insert(Loop.Body.begin() + 3, assign(Mask, Choice));
    Loop.Body.push_back(
        assign(Counter, HighExpr::makeBinop(NdOp::INT_SUB, Counter,
                                            HighExpr::makeConst(1, 4))));
    F.Body.insert(F.Body.begin() + 1, assign(Counter, parameter(1, T, A)));
    F.Body.insert(F.Body.begin() + 2, assign(Observed, parameter(0, T, A)));
    F.Body.back().RetVal = Observed;
    if (After)
      forwardPrivateFrameLoads(F, A);
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions Options;
    Options.TheArch = A;
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  }
  Source += R"(
static uint32_t effects, consumes, last_input;
int effect(void) { ++effects; return 0; }
int consume(uint32_t x, uint64_t address, uint32_t mask) {
  ++consumes;
  last_input = x;
  *(uint32_t *)(uintptr_t)address = x ^ mask;
  return 0;
}
int main(void) {
  uint32_t x = 0;
  for (unsigned i = 0; i < 4096; ++i) {
    x = i < 4 ? (uint32_t[]){0,1,UINT32_MAX,UINT32_C(0x80000000)}[i]
              : x * UINT32_C(1664525) + UINT32_C(1013904223);
    for (uint32_t n = 0; n < 5; ++n) {
      uint32_t mask = (x & 1) ? UINT32_C(0xa5a5a5a5) : UINT32_C(0x5a5a5a5a);
      uint32_t expected = n ? x ^ mask : x;
      effects = consumes = last_input = 0;
      if (before_alias_loop(x,n) != expected || consumes != n ||
          effects != ((x & 1) ? n : 0) || (n && last_input != x)) return 1;
      effects = consumes = last_input = 0;
      if (after_alias_loop(x,n) != expected || consumes != n ||
          effects != ((x & 1) ? n : 0) || (n && last_input != x)) return 2;
    }
  }
  return 0;
}
)";
  compileAndRun(Source);
}

TEST(HighFrameStoreForwarding, FollowsDominatingFrameAliases) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto Type = NdType::makeInt(4, false);
    auto Function = roundTrip(Architecture, Type);
    auto Alias = temporary(
        12, NdType::makeInt(getTargetRegInfo(Architecture).PointerSize, false),
        Architecture);
    Function.Body.insert(Function.Body.begin(),
                         assign(Alias, frameSlot(Architecture)));
    Function.Body[1].StoreAddr = Alias;
    Function.Body[2].RetVal->Operands[0] = Alias;
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_FALSE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, LearnsFrameAliasesAfterEarlierSpills) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto Type = NdType::makeInt(4, false);
    const auto PointerType =
        NdType::makeInt(getTargetRegInfo(Architecture).PointerSize, false);
    auto Function = roundTrip(Architecture, Type);
    auto Alias = temporary(12, PointerType, Architecture);
    Function.Body.insert(
        Function.Body.begin(),
        store(frameSlot(Architecture, 32), parameter(1, Type, Architecture)));
    Function.Body.insert(Function.Body.begin() + 1,
                         assign(Alias, frameSlot(Architecture)));
    Function.Body[2].StoreAddr = Alias;
    Function.Body.back().RetVal->Operands[0] = Alias;
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_FALSE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, DoesNotUseLaterAliasForEarlierReads) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto Type = NdType::makeInt(4, false);
    const auto PointerType =
        NdType::makeInt(getTargetRegInfo(Architecture).PointerSize, false);
    auto Function = roundTrip(Architecture, Type);
    auto Alias = temporary(12, PointerType, Architecture);
    auto Earlier = temporary(13, Type, Architecture);
    Function.Body.insert(Function.Body.begin() + 1,
                         assign(Earlier, HighExpr::makeLoad(Alias, Type)));
    Function.Body.insert(Function.Body.begin() + 2,
                         assign(Alias, frameSlot(Architecture)));
    Function.Body.back().RetVal = Earlier;
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body[1].Val));
  }
}

TEST(HighFrameStoreForwarding, RequiresExactTargetWidthForAddressViews) {
  for (Arch Architecture : Architectures)
    for (bool Reinterpret : {false, true})
      for (bool SameWidth : {false, true}) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(Reinterpret);
        SCOPED_TRACE(SameWidth);
        const auto Bytes = getTargetRegInfo(Architecture).PointerSize;
        auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
        auto View = [&](ExprPtr Address) {
          if (!SameWidth)
            Address->Type = NdType::makeInt(Bytes == 4 ? 8 : 4, true);
          auto Result = std::make_shared<HighExpr>();
          Result->Kind = Reinterpret ? ExprKind::BitCast : ExprKind::Cast;
          Result->Type = Result->CastTo = NdType::makeInt(Bytes, false);
          Result->Operands = {std::move(Address)};
          return Result;
        };
        Function.Body[0].StoreAddr = View(frameSlot(Architecture));
        Function.Body.back().RetVal->Operands[0] =
            View(frameSlot(Architecture));
        forwardPrivateFrameLoads(Function, Architecture);
        EXPECT_EQ(hasLoad(Function.Body.back().RetVal), !SameWidth);
      }
}

TEST(HighFrameStoreForwarding, PreservesNarrowStoredComplementsWhenExecuted) {
  std::vector<HighFunc> Functions;
  std::string Main = "int main(void) {\n";
  unsigned Index = 0;
  for (uint16_t Bytes : {1, 2})
    for (bool Signed : {false, true})
      for (bool Spilled : {false, true}) {
        const auto Type = NdType::makeInt(Bytes, Signed);
        auto Function = roundTrip(Arch::X64, Type);
        Function.Name = "stored_complement" + std::to_string(Index++);
        Function.ReturnType = NdType::makeInt(8, Signed);
        auto Value =
            HighExpr::makeUnary(NdOp::INT_NOT, parameter(0, Type, Arch::X64));
        Value->Type = Type;
        if (Spilled) {
          Function.Body[0].StoreVal = Value;
          forwardPrivateFrameLoads(Function, Arch::X64);
        } else {
          Function.FrameSize = 0;
          Function.Body = {returning(Value)};
        }
        simplifyExprSemantics(Function.Body);
        ASSERT_FALSE(hasLoad(Function.Body.back().RetVal));
        const std::string NativeType =
            (Signed ? "int" : "uint") + std::to_string(Bytes * 8) + "_t";
        Main += "for (uint32_t x = 0; x < 65536; ++x) {\n";
        Main += "if (" + Function.Name + "((" + NativeType + ")x) != (" +
                NativeType + ")(~(" + NativeType + ")x)) return " +
                std::to_string(Index) + "; }\n";
        Functions.push_back(std::move(Function));
      }
  Main += "return 0; }\n";
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit(Functions, Out, Options));
  compileAndRun(Source + Main);
}

TEST(HighFrameStoreForwarding, InvalidatesWritesToTheSameEmittedLocal) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    auto Before = temporary(10, Function.ReturnType, Architecture);
    Before->Var.RenameTag = 3;
    Before->Var.SSAVer = 1;
    auto After = temporary(11, Function.ReturnType, Architecture);
    After->Var.RenameTag = 3;
    After->Var.SSAVer = 2;
    Function.Body[0].StoreVal = Before;
    Function.Body.insert(Function.Body.begin() + 1,
                         assign(After, HighExpr::makeConst(7, 4)));
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, DistinguishesUnrenamedVariableKinds) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    auto Temp = temporary(10, Function.ReturnType, Architecture);
    auto Reg = temporary(10, Function.ReturnType, Architecture);
    Reg->Var.Kind = MedVar::Reg;
    Reg->Var.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
    Function.Body[0].StoreVal = Temp;
    Function.Body.insert(Function.Body.begin() + 1,
                         assign(Reg, HighExpr::makeConst(7, 4)));
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_FALSE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, InvalidatesWritesThroughStackVariables) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    auto Home = temporary(10, Function.ReturnType, Architecture);
    Home->Var.Kind = MedVar::Stack;
    Home->Var.StackOff = -16;
    Function.Body.insert(Function.Body.begin() + 1,
                         assign(Home, HighExpr::makeConst(7, 4)));
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, AliasDefinitionsUseTheEmittedLocalIdentity) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto PointerType =
        NdType::makeInt(getTargetRegInfo(Architecture).PointerSize, false);
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    auto Before = temporary(10, PointerType, Architecture);
    Before->Var.RenameTag = 3;
    Before->Var.SSAVer = 1;
    auto After = temporary(11, PointerType, Architecture);
    After->Var.RenameTag = 3;
    After->Var.SSAVer = 2;
    Function.Body.insert(Function.Body.begin(),
                         assign(Before, frameSlot(Architecture)));
    Function.Body[1].StoreAddr = Before;
    Function.Body.insert(Function.Body.begin() + 2,
                         assign(After, frameSlot(Architecture, 32)));
    Function.Body.back().RetVal->Operands[0] = Before;
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, StackHomesCannotBecomeImmutableAddressAliases) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto PointerType =
        NdType::makeInt(getTargetRegInfo(Architecture).PointerSize, false);
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    auto Home = temporary(10, PointerType, Architecture);
    Home->Var.Kind = MedVar::Stack;
    Home->Var.StackOff = -8;
    Function.Body.insert(Function.Body.begin(),
                         assign(Home, frameSlot(Architecture)));
    Function.Body.insert(
        Function.Body.begin() + 1,
        store(frameSlot(Architecture, 8), frameSlot(Architecture, 32)));
    Function.Body[2].StoreAddr = Home;
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, PreservesStoredBitsAcrossSignedIntegerViews) {
  std::vector<HighFunc> Functions;
  std::string Main = R"(
int main(void) {
  const uint64_t boundaries[] = {
    0, 1, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff,
    0x7fffffff, 0x80000000, 0xffffffff,
    UINT64_C(0x7fffffffffffffff), UINT64_C(0x8000000000000000), UINT64_MAX
  };
)";
  for (Arch Architecture : Architectures)
    for (uint16_t Bytes : {1, 2, 4, 8})
      for (bool Signed : {false, true}) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(Bytes);
        SCOPED_TRACE(Signed);
        const auto Stored = NdType::makeInt(Bytes, Signed);
        const auto Read = NdType::makeInt(Bytes, !Signed);
        auto Function = roundTrip(Architecture, Stored);
        Function.ReturnType = Read;
        Function.Body.back().RetVal->Type = Read;
        forwardPrivateFrameLoads(Function, Architecture);
        ASSERT_FALSE(hasLoad(Function.Body.back().RetVal));
        ASSERT_EQ(Function.Body.back().RetVal->Kind, ExprKind::Cast);
        EXPECT_EQ(Function.Body.back().RetVal->Type, Read);
        EXPECT_EQ(Function.Body.back().RetVal->Type->IsSigned, !Signed);
        if (Architecture != Arch::X64)
          continue;
        Function.Name = "stored_view" + std::to_string(Functions.size());
        const std::string Bits = std::to_string(Bytes * 8) + "_t";
        const std::string WriteType = (Signed ? "int" : "uint") + Bits;
        const std::string ReadType = (Signed ? "uint" : "int") + Bits;
        Main += "{ uint64_t x = 1; for (unsigned i = 0; i < 65536; ++i) {\n";
        Main += "x = x * UINT64_C(6364136223846793005) + 1;\n";
        Main += "uint64_t bits = i < sizeof(boundaries) / sizeof(*boundaries)"
                " ? boundaries[i] : x;\n";
        Main += WriteType + " stored = (" + WriteType + ")bits;\n";
        Main += ReadType + " expected; memcpy(&expected, &stored, "
                           "sizeof(expected));\n";
        Main += "if (" + Function.Name + "(stored) != expected) return " +
                std::to_string(Functions.size() + 1) + "; }}\n";
        Functions.push_back(std::move(Function));
      }
  Main += "return 0; }\n";
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit(Functions, Out, Options));
  compileAndRun("#include <string.h>\n" + Source + Main);
}

TEST(HighFrameStoreForwarding, InvalidatesUnknownAndOverlappingWrites) {
  for (Arch Architecture : Architectures)
    for (unsigned Variant = 0; Variant != 3; ++Variant) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Variant);
      auto Function = roundTrip(Architecture, NdType::makeInt(8, false));
      ExprPtr Address =
          Variant == 0
              ? parameter(1, frameSlot(Architecture)->Type, Architecture)
              : frameSlot(Architecture, Variant == 1 ? 12 : 8);
      Function.Body.insert(Function.Body.begin() + 1,
                           store(Address, HighExpr::makeConst(7, 4)));
      forwardPrivateFrameLoads(Function, Architecture);
      EXPECT_EQ(hasLoad(Function.Body.back().RetVal), Variant != 2);
    }
}

TEST(HighFrameStoreForwarding, DoesNotInventTheWidthOfAnAssignmentStore) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto Function = roundTrip(Architecture, NdType::makeInt(8, false));
    Function.Body[0] = assign(
        HighExpr::makeLoad(frameSlot(Architecture), NdType::makeInt(1, false)),
        parameter(0, NdType::makeInt(8, false), Architecture));
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, RetainsUnprovenAccessesAndFrameBounds) {
  for (Arch Architecture : Architectures)
    for (unsigned Variant = 0; Variant != 8; ++Variant) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Variant);
      auto Function = roundTrip(Architecture, NdType::makeInt(8, false));
      if (Variant == 0)
        Function.Body.back().RetVal->Type = NdType::makeInt(4, false);
      if (Variant == 1)
        Function.Body.back().RetVal->MemoryOrdering =
            NdMemoryOrdering::SequentiallyConsistent;
      if (Variant == 2)
        Function.Body[0].MemoryOrdering =
            NdMemoryOrdering::SequentiallyConsistent;
      if (Variant == 3)
        Function.FrameSize = 0;
      if (Variant == 4)
        Function.FrameSize = std::numeric_limits<int64_t>::min();
      if (Variant >= 5) {
        const uint64_t Distance = Variant == 5 ? 4 : Variant == 6 ? 0 : 72;
        Function.Body[0].StoreAddr = frameSlot(Architecture, Distance);
        Function.Body.back().RetVal->Operands[0] =
            frameSlot(Architecture, Distance);
      }
      forwardPrivateFrameLoads(Function, Architecture);
      EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
    }
}

TEST(HighFrameStoreForwarding, KeepsEffectsAndMalformedValuesOutOfSnapshots) {
  for (Arch Architecture : Architectures)
    for (unsigned Variant = 0; Variant != 10; ++Variant) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Variant);
      const auto Type = NdType::makeInt(4, false);
      auto Function = roundTrip(Architecture, Type);
      ExprPtr Value =
          HighExpr::makeBinop(NdOp::INT_ADD, parameter(0, Type, Architecture),
                              HighExpr::makeConst(1, 4));
      switch (Variant) {
      case 0:
        Value->Op = NdOp::ATOMIC_ADD;
        break;
      case 1:
        Value->Op = NdOp::ATOMIC_XCHG;
        break;
      case 2:
        Value->Op = NdOp::INT_DIV;
        break;
      case 3:
        Value->Operands[1] = nullptr;
        break;
      case 4:
        Value->Operands.pop_back();
        break;
      case 5:
        Value->Type = nullptr;
        break;
      case 6:
        Value->IndirectTarget = HighExpr::makeConst(7, 4);
        break;
      case 7:
        Value = HighExpr::makeUndef(4);
        break;
      case 8:
        Value = HighExpr::makeLoad(frameSlot(Architecture, 8), Type);
        break;
      case 9:
        Value = HighExpr::makeCall("effect", 0x2000, {});
        Value->Type = Type;
        break;
      }
      Function.Body[0].StoreVal = Value;
      forwardPrivateFrameLoads(Function, Architecture);
      EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
    }
}

TEST(HighFrameStoreForwarding, DoesNotEraseMalformedMemoryExpressions) {
  for (Arch Architecture : Architectures)
    for (unsigned Variant = 0; Variant != 4; ++Variant) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Variant);
      auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
      if (Variant == 3) {
        auto Address = frameSlot(Architecture);
        // A synthetic entry-SP leaf with children is not a valid address.
        Address->Operands[0]->Operands.push_back(HighExpr::makeConst(7, 4));
        Function.Body[0].StoreAddr = Address;
        Function.Body.back().RetVal->Operands[0] = Address;
      } else {
        auto Invalid =
            HighExpr::makeLoad(frameSlot(Architecture, 8), Function.ReturnType);
        if (Variant == 0)
          Invalid->Operands.clear();
        if (Variant == 1)
          Invalid->Operands.push_back(HighExpr::makeConst(7, 4));
        if (Variant == 2)
          Invalid->Type = nullptr;
        Function.Body.back().RetVal = HighExpr::makeBinop(
            NdOp::INT_ADD, Function.Body.back().RetVal, Invalid);
      }
      forwardPrivateFrameLoads(Function, Architecture);
      auto Observed = Function.Body.back().RetVal;
      if (Variant != 3)
        Observed = Observed->Operands[0];
      EXPECT_EQ(Observed->Kind, ExprKind::Load);
    }
}

TEST(HighFrameStoreForwarding, UnchangedCallInputsRetainSourceIdentity) {
  for (Arch A : Architectures)
    for (bool Assigned : {false, true}) {
      const auto T = NdType::makeInt(getTargetRegInfo(A).PointerSize, false);
      auto F = roundTrip(A, T);
      F.Entry = 0x1000;
      auto Call = HighExpr::makeCall("observe", 0x2000, {frameSlot(A)});
      Call->Type = Assigned ? T : NdType::makeVoid();
      HighStmt S;
      S.Addr = 0x1020;
      if (Assigned) {
        S = assign(temporary(10, T, A), Call);
        S.Addr = 0x1020;
      } else {
        S.Kind = StmtKind::Call;
        S.CallExpr = Call;
      }
      const HighSourceMap Sources = {
          observeHighStatement(F.Entry, {S.Addr, 0}, S)};
      F.Body.insert(F.Body.begin() + 1, std::move(S));
      Call.reset();
      forwardPrivateFrameLoads(F, A);
      const HighStatementSourceIndex Index(Sources);
      const auto Origin = Index.lookup(F.Entry, F.Body[1]);
      ASSERT_TRUE(Origin);
      EXPECT_EQ(Origin->Address, 0x1020u);
      EXPECT_EQ(Origin->Sequence, 0);
      EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
    }
}

TEST(HighFrameStoreForwarding, ForwardsCallInputsAndClearsFactsAfterTheCall) {
  for (Arch Architecture : Architectures)
    for (StmtKind Kind : {StmtKind::Assign, StmtKind::ExprStmt, StmtKind::Call,
                          StmtKind::Return}) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(static_cast<int>(Kind));
      const auto Type = NdType::makeInt(4, false);
      auto Function = roundTrip(Architecture, Type);
      auto Input = HighExpr::makeLoad(frameSlot(Architecture), Type);
      auto Call = HighExpr::makeCall("consume", 0x2000, {Input});
      Call->Type = Type;
      HighStmt Barrier;
      Barrier.Kind = Kind;
      if (Kind == StmtKind::Call)
        Barrier.CallExpr = Call;
      else if (Kind == StmtKind::Return)
        Barrier.RetVal = Call;
      else {
        Barrier.Val = Call;
        if (Kind == StmtKind::Assign)
          Barrier.Dst = temporary(1, Type, Architecture);
      }
      Function.Body.insert(Function.Body.begin() + 1, std::move(Barrier));
      if (Kind == StmtKind::Return)
        Function.Body.pop_back();
      forwardPrivateFrameLoads(Function, Architecture);
      const auto &Observed = Function.Body[1];
      const auto Rebuilt = Kind == StmtKind::Call     ? Observed.CallExpr
                           : Kind == StmtKind::Return ? Observed.RetVal
                                                      : Observed.Val;
      ASSERT_EQ(Rebuilt->Kind, ExprKind::Call);
      ASSERT_EQ(Rebuilt->Operands.size(), 1u);
      EXPECT_FALSE(hasLoad(Rebuilt->Operands[0]));
      EXPECT_EQ(Function.Body.front().Kind, StmtKind::Store);
      if (Kind != StmtKind::Return)
        EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
    }
}

TEST(HighFrameStoreForwarding, KeepsReadsAroundNestedCallsAndIndirectTargets) {
  for (Arch Architecture : Architectures)
    for (unsigned Variant = 0; Variant != 3; ++Variant) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Variant);
      auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
      const auto Read = Function.Body.back().RetVal;
      auto Effect = HighExpr::makeCall("effect", 0x2000, {});
      Effect->Type = Function.ReturnType;
      if (Variant == 0)
        Function.Body.back().RetVal =
            HighExpr::makeBinop(NdOp::INT_ADD, Read, Effect);
      else {
        auto Call = HighExpr::makeCall("consume", 0x3000, {Read});
        if (Variant == 1)
          Call->Operands.push_back(Effect);
        else
          Call->IndirectTarget = Effect;
        Function.Body.back().RetVal = Call;
      }
      forwardPrivateFrameLoads(Function, Architecture);
      EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
    }
}

TEST(HighFrameStoreForwarding, DoesNotCarryFactsAcrossBranchesOrCalls) {
  for (Arch Architecture : Architectures)
    for (bool Call : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
      HighStmt Barrier;
      if (Call) {
        Barrier.Kind = StmtKind::ExprStmt;
        Barrier.Val = HighExpr::makeCall("effect", 0x2000, {});
      } else {
        Barrier.Kind = StmtKind::If;
        Barrier.Cond = parameter(1, Function.ReturnType, Architecture);
        Barrier.Body = {
            store(frameSlot(Architecture), HighExpr::makeConst(7, 4))};
      }
      Function.Body.insert(Function.Body.begin() + 1, std::move(Barrier));
      forwardPrivateFrameLoads(Function, Architecture);
      EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
    }
}

TEST(HighFrameStoreForwarding, UnchangedCallsKeepTheirInstructionNavigation) {
  for (Arch A : Architectures)
    for (StmtKind Kind : {StmtKind::Assign, StmtKind::Call})
      for (bool Indirect : {false, true}) {
        SCOPED_TRACE(static_cast<int>(A));
        SCOPED_TRACE(static_cast<int>(Kind));
        SCOPED_TRACE(Indirect);
        auto F = roundTrip(A, NdType::makeInt(4, false));
        F.Entry = 0x1000;
        HighStmt Call;
        Call.Kind = Kind;
        Call.Addr = 0x1010;
        auto Expression =
            HighExpr::makeCall("effect", 0x2000, {HighExpr::makeConst(7, 4)});
        if (Indirect) {
          Expression->IsIndirectCall = true;
          Expression->IndirectTarget = parameter(
              1, NdType::makeInt(getTargetRegInfo(A).PointerSize, false), A);
        }
        if (Kind == StmtKind::Assign) {
          Call.Dst = temporary(20, F.ReturnType, A);
          Call.Val = std::move(Expression);
        } else {
          Call.CallExpr = std::move(Expression);
        }
        F.Body.insert(F.Body.begin() + 1, std::move(Call));
        const HighSourceMap Sources = {
            observeHighStatement(F.Entry, {0x1010, 3}, F.Body[1])};
        forwardPrivateFrameLoads(F, A);
        forwardPrivateFrameLoads(F, A);
        const auto Origin =
            HighStatementSourceIndex(Sources).lookup(F.Entry, F.Body[1]);
        ASSERT_TRUE(Origin);
        EXPECT_EQ(Origin->Address, 0x1010u);
        EXPECT_EQ(Origin->Sequence, 3);
        EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
      }
}

TEST(HighFrameStoreForwarding, OptimizesBothSidesOfACallIndependently) {
  for (Arch A : Architectures) {
    auto F = roundTrip(A, NdType::makeInt(4, false));
    auto Before = temporary(20, F.ReturnType, A);
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall(
        "effect", 0x2000, {HighExpr::makeLoad(frameSlot(A), F.ReturnType)});
    const auto SharedCall = Call.CallExpr;
    F.Body = {F.Body.front(),
              assign(Before, HighExpr::makeLoad(frameSlot(A), F.ReturnType)),
              Call, store(frameSlot(A), HighExpr::makeConst(7, 4)),
              F.Body.back()};
    forwardPrivateFrameLoads(F, A);
    EXPECT_FALSE(hasLoad(F.Body[1].Val));
    EXPECT_FALSE(hasLoad(F.Body[2].CallExpr->Operands[0]));
    EXPECT_TRUE(hasLoad(SharedCall->Operands[0]));
    EXPECT_FALSE(hasLoad(F.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, CapturedReadsRemoveOnlyRedundantWritebacks) {
  const auto A = Arch::X64;
  const auto Type = NdType::makeInt(8, false);
  auto F = roundTrip(A, Type);
  auto Captured = temporary(20, Type, A);
  F.Body = {assign(Captured, HighExpr::makeLoad(frameSlot(A), Type)),
            store(frameSlot(A, 24), Captured), store(frameSlot(A), Captured),
            returning(HighExpr::makeLoad(frameSlot(A), Type))};
  forwardPrivateFrameLoads(F, A);
  EXPECT_TRUE(hasLoad(F.Body[0].Val));
  EXPECT_EQ(F.Body[1].Kind, StmtKind::Store);
  EXPECT_EQ(F.Body[2].Kind, StmtKind::Block);
  EXPECT_FALSE(hasLoad(F.Body.back().RetVal));
  // The independent original read is retained; rewriting shared observations
  // never changes when memory was sampled.
  EXPECT_EQ(F.Body[0].Val->Kind, ExprKind::Load);
}

TEST(HighFrameStoreForwarding, CapturedReadFactsExpireOnWritesAndCalls) {
  const auto A = Arch::X64;
  const auto Type = NdType::makeInt(8, false);
  for (bool Call : {false, true}) {
    auto F = roundTrip(A, Type);
    auto Captured = temporary(20, Type, A);
    HighStmt Barrier = assign(Captured, HighExpr::makeConst(99, 8));
    if (Call) {
      Barrier.Kind = StmtKind::Call;
      Barrier.Dst.reset();
      Barrier.Val.reset();
      Barrier.CallExpr = HighExpr::makeCall("effect", 0x2000, {});
    }
    F.Body = {assign(Captured, HighExpr::makeLoad(frameSlot(A), Type)), Barrier,
              store(frameSlot(A), Captured), returning(Captured)};
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[2].Kind, StmtKind::Store);
  }
}

TEST(HighFrameStoreForwarding, NestedArgumentEffectsDoNotUseEarlierFacts) {
  auto F = roundTrip(Arch::X64, NdType::makeInt(4, false));
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(
      "outer", 0x2000,
      {HighExpr::makeCall("mutate", 0x3000, {}),
       HighExpr::makeLoad(frameSlot(Arch::X64), F.ReturnType)});
  F.Body.insert(F.Body.begin() + 1, Call);
  forwardPrivateFrameLoads(F, Arch::X64);
  EXPECT_TRUE(hasLoad(F.Body[1].CallExpr->Operands[1]));
  EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
}

TEST(HighFrameStoreForwarding, BranchesAndLoopBodiesHavePrivateRegions) {
  for (bool Loop : {false, true}) {
    auto F = roundTrip(Arch::X64, NdType::makeInt(4, false));
    HighStmt Region;
    Region.Kind = Loop ? StmtKind::While : StmtKind::If;
    Region.Cond = parameter(1, F.ReturnType, Arch::X64);
    Region.Body = {
        store(frameSlot(Arch::X64), HighExpr::makeConst(7, 4)),
        assign(temporary(20, F.ReturnType, Arch::X64),
               HighExpr::makeLoad(frameSlot(Arch::X64), F.ReturnType))};
    F.Body.insert(F.Body.begin() + 1, Region);
    forwardPrivateFrameLoads(F, Arch::X64);
    EXPECT_FALSE(hasLoad(F.Body[1].Body[1].Val));
    EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, DoesNotForwardPastAnAlternateEntry) {
  auto F = roundTrip(Arch::X64, NdType::makeInt(4, false));
  F.Body.back().Addr = 0x3000;
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = 0x3000;
  F.Body.insert(F.Body.begin(), Jump);
  forwardPrivateFrameLoads(F, Arch::X64);
  EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
}

TEST(HighFrameStoreForwarding, SignExtensionAndBooleanInversionExecuteExactly) {
  std::string Source;
  for (unsigned Bytes : {1u, 2u, 4u}) {
    const auto Type = NdType::makeInt(8, false);
    auto Input = parameter(0, Type, Arch::X64);
    const auto Shift = HighExpr::makeConst(64 - Bytes * 8, 8);
    auto Left = HighExpr::makeBinop(NdOp::INT_LEFT, Input, Shift);
    Left->Type = Type;
    auto Right = HighExpr::makeBinop(NdOp::INT_ASHR, Left, Shift);
    Right->Type = Type;
    auto F = roundTrip(Arch::X64, Type);
    F.Name = "signed_" + std::to_string(Bytes);
    F.FrameSize = 0;
    F.Body = {returning(Right)};
    EXPECT_TRUE(simplifyAllExprs(F.Body));
    EXPECT_EQ(F.Body.back().RetVal->Kind, ExprKind::UnaryOp);
    EXPECT_EQ(F.Body.back().RetVal->Op, NdOp::INT_SEXT);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
    Source += Text;
  }
  Source += R"(
int main(void) {
  uint64_t inputs[] = {0,1,127,128,255,256,32767,32768,65535,
                       0x7fffffff,0x80000000,0xffffffff,UINT64_MAX};
  for (unsigned i=0;i<sizeof(inputs)/sizeof(inputs[0]);++i) {
    uint64_t x=inputs[i];
    if (signed_1(x)!=(uint64_t)(int64_t)(int8_t)x) return 1;
    if (signed_2(x)!=(uint64_t)(int64_t)(int16_t)x) return 2;
    if (signed_4(x)!=(uint64_t)(int64_t)(int32_t)x) return 3;
  }
  return 0;
})";
  compileAndRun(Source);
}

TEST(HighFrameStoreForwarding, InvertedWidenedPredicateKeepsNarrowSignedTest) {
  const auto T = NdType::makeInt(4, true);
  HighFunc F;
  F.Name = "status_guard";
  F.ReturnType = T;
  F.Params = {{"arg0", T}};
  auto Compare =
      HighExpr::makeBinop(NdOp::INT_SLESSEQUAL, HighExpr::makeConst(0, 4),
                          parameter(0, T, Arch::X64));
  auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, Compare);
  Extended->Type = NdType::makeInt(8, false);
  HighStmt Guard;
  Guard.Kind = StmtKind::IfElse;
  Guard.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, Extended, HighExpr::makeConst(0, 8));
  Guard.ElseBody = {returning(HighExpr::makeConst(11, 4))};
  F.Body = {Guard, returning(HighExpr::makeConst(7, 4))};
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  EXPECT_EQ(Source.find("if ((uint64_t)"), std::string::npos) << Source;
  EXPECT_NE(Source.find("arg0 >= 0"), std::string::npos) << Source;
  Source += R"(
int main(void) {
  int32_t inputs[]={INT32_MIN,-1,0,1,INT32_MAX};
  for (unsigned i=0;i<sizeof(inputs)/sizeof(inputs[0]);++i)
    if (status_guard(inputs[i])!=(inputs[i]>=0 ? 11 : 7)) return 1;
  return 0;
})";
  compileAndRun(Source);
}

TEST(HighFrameStoreForwarding, RejectsWritesToTheSyntheticEntryStackPointer) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    Function.Body.insert(
        Function.Body.begin() + 1,
        assign(entryStackPointer(Architecture), frameSlot(Architecture, 32)));
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, BoundsRenderedExpansionOfSharedDags) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    auto Value = parameter(0, Function.ReturnType, Architecture);
    // Only 21 distinct nodes, but over two million rendered occurrences.
    for (unsigned Level = 0; Level != 20; ++Level)
      Value = HighExpr::makeBinop(NdOp::INT_ADD, Value, Value);
    Function.Body[0].StoreVal = Value;
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, DoesNotForwardCyclicValues) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto Function = roundTrip(Architecture, NdType::makeInt(4, false));
    auto Value = HighExpr::makeBinop(
        NdOp::INT_ADD, parameter(0, Function.ReturnType, Architecture),
        HighExpr::makeConst(1, 4));
    Value->Operands[1] = Value;
    Function.Body[0].StoreVal = Value;
    forwardPrivateFrameLoads(Function, Architecture);
    EXPECT_TRUE(hasLoad(Function.Body.back().RetVal));
    Value->Operands[1] = nullptr;
  }
}

ExprPtr integerView(ExprPtr Value, TypeRef Type) {
  auto Result = std::make_shared<HighExpr>();
  Result->Kind = ExprKind::Cast;
  Result->Type = Result->CastTo = std::move(Type);
  Result->Operands = {std::move(Value)};
  return Result;
}

HighStmt boundCall(Arch Architecture, ExprPtr Argument) {
  auto Hint = std::make_shared<SourceCallTypeHint>();
  Hint->Signature.Origin = SourceFunctionTypeHint::OriginKind::ExplicitSource;
  Hint->Signature.ReturnType = NdType::makeVoid();
  Hint->Signature.Parameters = {{"value", Argument->Type}};
  std::string Error;
  EXPECT_TRUE(assignDarwinScalarSourceABI(Hint->Signature, Architecture, Error))
      << Error;
  HighStmt Result;
  Result.Kind = StmtKind::Call;
  Result.CallExpr = HighExpr::makeCall("observe", 0x2000, {Argument});
  Result.CallExpr->Type = NdType::makeVoid();
  Result.CallExpr->SourceCallHint = std::move(Hint);
  return Result;
}

std::string statementText(const HighFunc &Function) {
  std::string Result;
  for (const auto &S : Function.Body)
    Result += S.str();
  return Result;
}

TEST(HighBoundPrivateFrameCopies, ExecutesSnapshotsAcrossBranchesAndSlotReuse) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    std::vector<HighFunc> Functions;
    std::string Checks;
    for (uint16_t Bytes : {1, 2, 4, 8}) {
      const auto Type = NdType::makeInt(Bytes, false);
      HighFunc F;
      F.Name = "reused_frame_" + std::to_string(Bytes);
      F.FrameSize = 64;
      F.ReturnType = Type;
      F.Params = {{"choose", NdType::makeInt(8, false)},
                  {"first", Type},
                  {"second", Type}};
      HighStmt Branch;
      Branch.Kind = StmtKind::IfElse;
      Branch.Cond = parameter(0, F.Params[0].Type, Architecture);
      Branch.Body = {assign(temporary(1, Type, Architecture),
                            temporary(0, Type, Architecture))};
      Branch.ElseBody = {assign(temporary(1, Type, Architecture),
                                integerView(temporary(0, Type, Architecture),
                                            NdType::makeInt(Bytes, true)))};
      F.Body = {
          store(frameSlot(Architecture), parameter(1, Type, Architecture)),
          assign(temporary(0, Type, Architecture),
                 HighExpr::makeLoad(frameSlot(Architecture), Type)),
          Branch,
          store(frameSlot(Architecture), parameter(2, Type, Architecture)),
          returning(HighExpr::makeBinop(
              NdOp::INT_XOR, temporary(1, Type, Architecture),
              HighExpr::makeLoad(frameSlot(Architecture), Type)))};
      ASSERT_TRUE(forwardBoundPrivateFrameCopies(F, Architecture));
      eliminateHighDeadPhiCopies(F);
      const auto Report = analyzeHighSourceFlow(F, true);
      ASSERT_TRUE(Report.Complete);
      ASSERT_TRUE(Report.Items.empty());
      walkStmts(F.Body, [&](const HighStmt &S) {
        EXPECT_NE(S.Kind, StmtKind::Store);
        forEachRhsExpr(S, [&](const ExprPtr &E) { EXPECT_FALSE(hasLoad(E)); });
      });
      const auto Ty = "uint" + std::to_string(Bytes * 8) + "_t";
      Checks += "if (" + F.Name + "(i & 1, (" + Ty + ")a, (" + Ty + ")b) != (" +
                Ty + ")(a ^ b)) return " + std::to_string(Bytes) + ";\n";
      Functions.push_back(std::move(F));
    }
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Architecture;
    Options.EmitComments = false;
    ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    compileAndRun(Source + R"(
int main(void) {
  uint64_t a = 0, b = UINT64_MAX;
  for (unsigned i = 0; i < 4096; ++i) {
)" + Checks + R"(
    a = a * UINT64_C(6364136223846793005) + 1;
    b = (b << 7) | (b >> 57);
    b ^= a;
  }
  return 0;
}
)");
  }
}

TEST(HighBoundPrivateFrameCopies, IntersectsAllReachingStores) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (unsigned Variant = 0; Variant != 4; ++Variant) {
      SCOPED_TRACE(Variant);
      const auto Type = NdType::makeInt(8, false);
      auto F = roundTrip(A, Type);
      F.Params.push_back({"other", Type});
      HighStmt Branch;
      Branch.Kind = StmtKind::IfElse;
      Branch.Cond = parameter(0, Type, A);
      Branch.Body = {F.Body[0]};
      Branch.ElseBody = {F.Body[0]};
      if (Variant == 1)
        Branch.ElseBody.clear();
      if (Variant == 2)
        Branch.ElseBody[0].StoreVal = parameter(1, Type, A);
      if (Variant == 3)
        Branch.ElseBody[0].StoreVal =
            integerView(parameter(0, Type, A), NdType::makeInt(8, true));
      F.Body[0] = Branch;
      const auto Before = statementText(F);
      const bool Expected = Variant == 0 || Variant == 3;
      EXPECT_EQ(forwardBoundPrivateFrameCopies(F, A), Expected);
      EXPECT_EQ(hasLoad(F.Body.back().RetVal), !Expected);
      if (!Expected)
        EXPECT_EQ(statementText(F), Before);
    }
}

TEST(HighBoundPrivateFrameCopies, KeepsFactsSeparateAcrossGuardContexts) {
  for (Arch A : {Arch::AArch64, Arch::X64}) {
    const auto T = NdType::makeInt(8, false);
    auto F = roundTrip(A, T);
    F.Params.push_back({"other", T});
    HighStmt Store;
    Store.Kind = StmtKind::IfElse;
    Store.Cond = parameter(0, T, A);
    Store.Body = {store(frameSlot(A), HighExpr::makeConst(71, 8))};
    Store.ElseBody = {store(frameSlot(A), HighExpr::makeConst(23, 8))};
    HighStmt Read;
    Read.Kind = StmtKind::IfElse;
    Read.Cond = parameter(0, T, A);
    Read.Body = {F.Body.back()};
    Read.ElseBody = {F.Body.back()};
    F.Body = {Store, Read};
    ASSERT_TRUE(forwardBoundPrivateFrameCopies(F, A));
    EXPECT_FALSE(hasLoad(F.Body[1].Body[0].RetVal));
    EXPECT_FALSE(hasLoad(F.Body[1].ElseBody[0].RetVal));
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = A;
    ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
    compileAndRun(Source + R"(
int main(void) {
  return frame_round_trip(0, 0) != 23 || frame_round_trip(1, 0) != 71 ||
         frame_round_trip(UINT64_MAX, 0) != 71;
}
)");
  }
}

TEST(HighBoundPrivateFrameCopies, InvalidatesWritesToTheSameSourceLocal) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (bool Renamed : {false, true}) {
      const auto T = NdType::makeInt(8, false);
      auto F = roundTrip(A, T);
      auto V = temporary(0, T, A);
      auto W = temporary(Renamed ? 1 : 0, T, A);
      if (Renamed)
        V->Var.RenameTag = W->Var.RenameTag = 12;
      F.Body[0].StoreVal = V;
      F.Body.insert(F.Body.begin(), assign(V, parameter(0, T, A)));
      F.Body.insert(F.Body.begin() + 2,
                    assign(parameter(0, T, A), HighExpr::makeConst(99, 8)));
      F.Body.insert(F.Body.begin() + 3, assign(W, HighExpr::makeConst(12, 8)));
      ASSERT_TRUE(forwardBoundPrivateFrameCopies(F, A));
      EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
    }
}

TEST(HighBoundPrivateFrameCopies, RequiresInitializedInvariantFrameAliases) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (unsigned Variant = 0; Variant != 4; ++Variant) {
      SCOPED_TRACE(Variant);
      const auto T = NdType::makeInt(8, false);
      auto F = roundTrip(A, T);
      auto Alias = temporary(20, T, A);
      HighStmt Define;
      Define.Kind = StmtKind::IfElse;
      Define.Cond = parameter(0, T, A);
      Define.Body = {assign(Alias, frameSlot(A))};
      Define.ElseBody = {assign(Alias, frameSlot(A, Variant == 2 ? 24 : 16))};
      if (Variant == 1)
        Define.ElseBody.clear();
      F.Body[0].StoreAddr = Alias;
      F.Body[1].RetVal = HighExpr::makeLoad(Alias, T);
      F.Body.insert(F.Body.begin() + (Variant == 3 ? 1 : 0), Define);
      const auto Before = statementText(F);
      EXPECT_EQ(forwardBoundPrivateFrameCopies(F, A), Variant == 0);
      if (Variant != 0)
        EXPECT_EQ(statementText(F), Before);
    }
}

TEST(HighBoundPrivateFrameCopies, LaterFrameAssignmentCannotRebindEntryInput) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (bool Renamed : {false, true}) {
      const auto T = NdType::makeInt(8, false);
      auto F = roundTrip(A, T);
      auto Input = parameter(0, T, A);
      auto Destination = Renamed ? temporary(20, T, A) : parameter(0, T, A);
      if (Renamed)
        Input->Var.RenameTag = Destination->Var.RenameTag = 7;
      F.Body = {store(Input, HighExpr::makeConst(7, 8)),
                assign(Destination, frameSlot(A)),
                returning(HighExpr::makeLoad(Destination, T))};
      const auto Before = statementText(F);
      EXPECT_FALSE(forwardBoundPrivateFrameCopies(F, A));
      EXPECT_EQ(statementText(F), Before);
    }
}

TEST(HighBoundPrivateFrameCopies, OrdinaryConversionsDoNotBecomePhiCopies) {
  constexpr auto A = Arch::AArch64;
  const auto T = NdType::makeInt(8, false);
  for (const auto &Destination : {NdType::makeFloat(8), NdType::makeInt(4)}) {
    auto F = roundTrip(A, T);
    F.Body.insert(F.Body.begin(),
                  assign(temporary(20, Destination, A), parameter(0, T, A)));
    ASSERT_TRUE(forwardBoundPrivateFrameCopies(F, A));
    EXPECT_FALSE(F.Body[0].IsPhiCopy);
  }
}

TEST(HighFrameStoreForwarding,
     NarrowN32AddressAliasesDoNotProvePrivateStorage) {
  for (const Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    const auto Narrow = NdType::makeInt(4, false);
    auto F = roundTrip(A, Narrow);
    auto Alias = temporary(12, Narrow, A);
    auto Truncated = HighExpr::makeBinop(NdOp::SUBBYTES, frameSlot(A),
                                         HighExpr::makeConst(0, 4));
    Truncated->Type = Narrow;
    F.Body[0].StoreAddr = Alias;
    F.Body[1].RetVal->Operands[0] = Alias;
    F.Body.insert(F.Body.begin(), assign(Alias, Truncated));
    const auto Before = statementText(F);
    forwardPrivateFrameLoads(F, A);
    EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
    EXPECT_EQ(statementText(F), Before);
    F.Body.back().RetVal = parameter(0, Narrow, A);
    elimUnreadPrivateFrameStores(F, A);
    EXPECT_TRUE(llvm::any_of(
        F.Body, [](const HighStmt &S) { return S.Kind == StmtKind::Store; }));
  }
}

TEST(HighBoundPrivateFrameCopies, AliasViewsMustRetainTheFullPointerWidth) {
  constexpr auto A = Arch::AArch64;
  const auto T = NdType::makeInt(8, false);
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = roundTrip(A, T);
    auto Dst = temporary(20, T, A);
    auto Use = temporary(20, T, A);
    if (Variant == 0 || Variant == 1) {
      Dst->Type = NdType::makeInt(4, false);
      if (Variant == 0)
        Dst->Var.Size = 4;
    } else if (Variant == 2) {
      Use->Type = NdType::makeFloat(8);
    } else {
      Use->Var.Size = 4;
    }
    F.Body[0].StoreAddr = Use;
    F.Body.back().RetVal = HighExpr::makeLoad(Use, T);
    F.Body.insert(F.Body.begin(), assign(Dst, frameSlot(A)));
    const auto Before = statementText(F);
    EXPECT_FALSE(forwardBoundPrivateFrameCopies(F, A));
    EXPECT_EQ(statementText(F), Before);
  }
}

TEST(HighBoundPrivateFrameCopies, CallsRequireABIBindingAndNoFrameEscape) {
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (unsigned Variant = 0; Variant != 7; ++Variant) {
      SCOPED_TRACE(Variant);
      const auto T = NdType::makeInt(8, false);
      auto F = roundTrip(A, T);
      auto Call = boundCall(A, parameter(0, T, A));
      switch (Variant) {
      case 0:
        break;
      case 1:
        Call.CallExpr->SourceCallHint = nullptr;
        break;
      case 2:
        Call.CallExpr->Operands[0] = frameSlot(A);
        break;
      case 3:
        Call.CallExpr->IndirectTarget = frameSlot(A);
        break;
      case 4:
        Call.CallExpr->Operands.push_back(frameSlot(A));
        break;
      case 5:
        Call.CallExpr->Operands[0] = temporary(20, T, A);
        F.Body.insert(F.Body.begin(),
                      assign(temporary(20, T, A), frameSlot(A)));
        break;
      case 6:
        Call.CallExpr->IntrinsicOutputs = {temporary(2, T, A)->Var};
        break;
      }
      F.Body.insert(F.Body.end() - 1, Call);
      const auto Before = statementText(F);
      EXPECT_EQ(forwardBoundPrivateFrameCopies(F, A), Variant == 0);
      EXPECT_EQ(F.Body[F.Body.size() - 2].CallExpr, Call.CallExpr);
      if (Variant != 0)
        EXPECT_EQ(statementText(F), Before);
    }
}

TEST(HighBoundPrivateFrameCopies, RejectsEscapesEffectsAndIncompleteFlow) {
  for (unsigned Variant = 0; Variant != 15; ++Variant) {
    SCOPED_TRACE(Variant);
    constexpr auto A = Arch::AArch64;
    const auto T = NdType::makeInt(8, false);
    auto F = roundTrip(A, T);
    HighStmt Extra;
    switch (Variant) {
    case 0:
      Extra = store(parameter(0, T, A), frameSlot(A));
      break;
    case 1:
      Extra = returning(frameSlot(A));
      break;
    case 2:
      Extra.Kind = StmtKind::ExprStmt;
      Extra.Val = std::make_shared<HighExpr>();
      Extra.Val->Kind = ExprKind::Addr;
      Extra.Val->Operands = {parameter(0, T, A)};
      break;
    case 3:
      F.Body[0].MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      break;
    case 4:
      F.Body.back().RetVal->MemoryOrdering = NdMemoryOrdering::Acquire;
      break;
    case 5:
      F.Body.back().RetVal->Op = NdOp::ATOMIC_ADD;
      break;
    case 6:
      Extra = assign(entryStackPointer(A), parameter(0, T, A));
      break;
    case 7:
      Extra.Kind = StmtKind::Goto;
      Extra.GotoTarget = 0x8000;
      break;
    case 8:
      Extra.Kind = StmtKind::While;
      Extra.Cond = parameter(0, T, A);
      break;
    case 9:
      F.Body[0].Addr = 0x8000;
      Extra.Kind = StmtKind::Goto;
      Extra.GotoTarget = 0x8000;
      break;
    case 10:
      F.Body[0].StoreAddr = frameSlot(A, 72);
      break;
    case 11:
      F.Body[0].StoreVal->Operands = {HighExpr::makeConst(12, 8)};
      break;
    case 12:
      F.Body[0].Body = {boundCall(A, parameter(0, T, A))};
      break;
    case 13:
      F.Body.back().RetVal->Operands[0] = nullptr;
      break;
    case 14:
      F.Body[0].CallExpr = boundCall(A, parameter(0, T, A)).CallExpr;
      break;
    }
    F.Body.insert(F.Body.end() - 1, Extra);
    const auto OriginalLoad = F.Body.back().RetVal;
    EXPECT_FALSE(forwardBoundPrivateFrameCopies(F, A));
    EXPECT_EQ(F.Body.back().RetVal, OriginalLoad);
  }
}

TEST(HighBoundPrivateFrameCopies, KeepsOverlappingAndMixedWidthSlots) {
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    constexpr auto A = Arch::AArch64;
    const auto T = NdType::makeInt(8, false);
    auto F = roundTrip(A, T);
    const auto Other = Variant == 2
                           ? NdType::makeFloat(8)
                           : NdType::makeInt(Variant == 0 ? 4 : 8, false);
    if (Variant == 3)
      F.Body[0].StoreVal = HighExpr::makeBinop(
          NdOp::INT_ADD, parameter(0, T, A), HighExpr::makeConst(1, 8));
    else
      F.Body.insert(
          F.Body.end() - 1,
          store(frameSlot(A, Variant == 1 ? 20 : 16), temporary(2, Other, A)));
    EXPECT_FALSE(forwardBoundPrivateFrameCopies(F, A));
    EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
  }
}

TEST(HighFrameStoreForwarding, OverwritesWithinOneRegionKeepTheFinalWrite) {
  for (const auto A : Architectures) {
    const auto T = NdType::makeInt(4, false);
    for (const bool Same : {false, true}) {
      auto F = roundTrip(A, T);
      auto First = store(frameSlot(A), HighExpr::makeConst(3, 4));
      First.Addr = 0x1000;
      F.Body = {First, store(frameSlot(A, 24), HighExpr::makeConst(8, 4)),
                store(frameSlot(A), HighExpr::makeConst(Same ? 3 : 5, 4)),
                returning(HighExpr::makeLoad(frameSlot(A), T))};
      forwardPrivateFrameLoads(F, A);
      EXPECT_EQ(F.Body[Same ? 2 : 0].Kind, StmtKind::Block);
      EXPECT_EQ(F.Body[Same ? 0 : 2].Kind, StmtKind::Store);
      EXPECT_EQ(F.Body[0].Addr, 0x1000u);
      EXPECT_FALSE(hasLoad(F.Body.back().RetVal));
    }
  }
}

TEST(HighFrameStoreForwarding, OverwriteProofStopsAtObservableBoundaries) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    auto F = roundTrip(A, T);
    HighStmt Between;
    Between.Kind = StmtKind::ExprStmt;
    if (Variant == 0)
      Between.Val = HighExpr::makeLoad(parameter(0, T, A), T);
    else if (Variant == 1)
      Between.Val = HighExpr::makeCall("observe", 0x2000, {frameSlot(A)});
    else if (Variant == 2)
      Between.Val = HighExpr::makeBinop(
          NdOp::INT_DIV, HighExpr::makeConst(7, 8), parameter(0, T, A));
    else {
      Between.Kind = StmtKind::Store;
      Between.StoreAddr = frameSlot(A, 12);
      Between.StoreVal = HighExpr::makeConst(7, 4);
    }
    F.Body.insert(F.Body.begin() + 1, Between);
    F.Body.insert(F.Body.end() - 1,
                  store(frameSlot(A), HighExpr::makeConst(9, 8)));
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[0].Kind, StmtKind::Store) << Variant;
  }
}

TEST(HighFrameStoreForwarding, StackHomeReadObservesAnOverwrittenStore) {
  for (Arch Architecture : Architectures) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    auto F = roundTrip(Architecture, NdType::makeInt(4, false));
    // The Stack home names the bytes both stores write, as in
    // InvalidatesWritesThroughStackVariables. Reading it observes the first.
    auto Home = temporary(10, F.ReturnType, Architecture);
    Home->Var.Kind = MedVar::Stack;
    Home->Var.StackOff = -16;
    auto Read = temporary(11, F.ReturnType, Architecture);
    F.Body = {store(frameSlot(Architecture), HighExpr::makeConst(3, 4)),
              assign(Read, Home),
              store(frameSlot(Architecture), HighExpr::makeConst(5, 4)),
              returning(Read)};
    forwardPrivateFrameLoads(F, Architecture);
    EXPECT_EQ(F.Body[0].Kind, StmtKind::Store);
  }
}

TEST(HighFrameStoreForwarding, UnreachableOverwriteCannotDeleteAReachingStore) {
  const auto A = Arch::X64;
  auto F = roundTrip(A, NdType::makeInt(8, false));
  F.Body = {store(frameSlot(A), HighExpr::makeConst(3, 8)),
            returning(frameSlot(A)),
            store(frameSlot(A), HighExpr::makeConst(5, 8))};
  forwardPrivateFrameLoads(F, A);
  EXPECT_EQ(F.Body[0].Kind, StmtKind::Store);
}

TEST(HighFrameStoreForwarding,
     EntryPreservedRegisterSpillReadAsDataStaysDefined) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  auto SP = entryStackPointer(A)->Var;
  auto Saved = SP;
  Saved.Id = 901;
  Saved.RegOff = x86reg::RDI;
  auto Address = temporary(902, T, A)->Var;
  auto Result = temporary(903, T, A)->Var;
  const auto Op = [](NdOp Opcode, MedVar Output,
                     std::initializer_list<MedVar> Inputs) {
    MedOp O;
    O.Opcode = Opcode;
    O.Output = Output;
    for (const auto &Input : Inputs)
      O.addInput(Input);
    return O;
  };
  MedFunc Med;
  Med.Name = "saved_as_data";
  Med.Entry = 0x1000;
  Med.FrameSize = 16;
  Med.CC = CallingConv::Win64;
  MedBlock Block;
  Block.Id = 0;
  Block.StartAddr = Med.Entry;
  Block.Ops = {Op(NdOp::COPY, SP, {SP}),
               Op(NdOp::COPY, Saved, {Saved}),
               Op(NdOp::INT_SUB, Address, {SP, MedVar::makeConst(8, 8)}),
               Op(NdOp::STORE, {}, {Address, Saved}),
               Op(NdOp::LOAD, Result, {Address}),
               Op(NdOp::RETURN, {}, {Result})};
  for (size_t I = 0; I < Block.Ops.size(); ++I)
    Block.Ops[I].Addr = Med.Entry + I;
  Med.Blocks = {Block};
  MedToHighConverter Converter;
  for (unsigned Variant = 0; Variant != 3; ++Variant) {
    if (Variant) {
      Result = Saved;
      Result.SSAVer = 1;
      Med.Blocks[0].Ops[4].Output = Result;
      Med.Blocks[0].Ops[5].Inputs[0] =
          Variant == 1 ? Result : MedVar::makeConst(0, 8);
    }
    auto High = Converter.convert(Med, A);
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = A;
    Options.Format = BinaryFormat::COFF;
    ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
    // Its unknown entry value must remain an explicit observation. Erasing
    // only the initializing store leaves an uninitialized C frame read.
    EXPECT_EQ(Source.find("incoming register has no definition") !=
                  std::string::npos,
              Variant != 2)
        << Source;
    EXPECT_EQ(Source.find("unknown register"), std::string::npos) << Source;
  }
}

TEST(HighBoundPrivateFrameCopies, RejectsCyclesAndBudgetExhaustionAtomically) {
  constexpr auto A = Arch::AArch64;
  const auto T = NdType::makeInt(8, false);
  auto F = roundTrip(A, T);
  auto Cyclic = integerView(parameter(0, T, A), T);
  Cyclic->Operands[0] = Cyclic;
  F.Body[0].StoreVal = Cyclic;
  EXPECT_FALSE(forwardBoundPrivateFrameCopies(F, A));
  EXPECT_TRUE(hasLoad(F.Body.back().RetVal));
  Cyclic->Operands[0] = nullptr;
  F = roundTrip(A, T);
  F.Body.insert(F.Body.begin(), 100001, HighStmt{});
  const auto Original = F.Body.back().RetVal;
  EXPECT_FALSE(forwardBoundPrivateFrameCopies(F, A));
  EXPECT_EQ(F.Body.back().RetVal, Original);
}

TEST(HighFrameStoreForwarding, CapturedWritebackCrossesAnOrdinaryBranch) {
  for (const auto A : Architectures) {
    const auto T = NdType::makeInt(8, false);
    auto F = roundTrip(A, T);
    auto Saved = temporary(1, T, A);
    HighStmt Branch;
    Branch.Kind = StmtKind::If;
    Branch.Cond = parameter(0, T, A);
    Branch.Body = {store(frameSlot(A), Saved)};
    Branch.Body[0].Addr = 0x1040;
    // The source cell is allowed to escape later; the proof concerns the
    // unchanged bits at this writeback, not whole-function frame privacy.
    F.Body = {assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Branch,
              returning(frameSlot(A))};
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[1].Body[0].Kind, StmtKind::Block);
    EXPECT_EQ(F.Body[1].Body[0].Addr, 0x1040u);
    EXPECT_TRUE(hasLoad(F.Body[0].Val));
  }
}

TEST(HighFrameStoreForwarding, JoinProofRunsOnlyWhenRequested) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (const bool AcrossJoins : {false, true}) {
    auto F = roundTrip(A, T);
    auto Saved = temporary(1, T, A);
    HighStmt Branch;
    Branch.Kind = StmtKind::If;
    Branch.Cond = parameter(0, T, A);
    Branch.Body = {store(frameSlot(A), Saved)};
    F.Body = {assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Branch,
              returning(frameSlot(A))};
    EXPECT_EQ(forwardPrivateFrameLoads(F, A, AcrossJoins), AcrossJoins);
    EXPECT_EQ(F.Body[1].Body[0].Kind,
              AcrossJoins ? StmtKind::Block : StmtKind::Store);
    // The proof removes the writeback once.
    EXPECT_EQ(forwardPrivateFrameLoads(F, A, /*AcrossJoins=*/true),
              !AcrossJoins);
    EXPECT_EQ(F.Body[1].Body[0].Kind, StmtKind::Block);
  }
}

TEST(HighFrameStoreForwarding, JoinedWritebackNeedsEveryIncomingValue) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (const bool Agree : {false, true}) {
    auto F = roundTrip(A, T);
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Cond = parameter(0, T, A);
    Branch.Body = {store(frameSlot(A), HighExpr::makeConst(3, 8))};
    Branch.ElseBody = {
        store(frameSlot(A), HighExpr::makeConst(Agree ? 3 : 5, 8))};
    F.Body = {Branch, store(frameSlot(A), HighExpr::makeConst(3, 8)),
              returning(frameSlot(A))};
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[1].Kind, Agree ? StmtKind::Block : StmtKind::Store);
  }
}

TEST(HighFrameStoreForwarding, BranchWritebackKeepsClobberedOrChangedBits) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (unsigned Variant = 0; Variant != 6; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = roundTrip(A, T);
    auto Saved = temporary(1, T, A);
    HighStmt Effect;
    Effect.Kind = StmtKind::ExprStmt;
    if (Variant == 0)
      Effect.Val = HighExpr::makeCall("modify", 0x2000, {frameSlot(A)});
    else if (Variant == 1)
      Effect = store(parameter(0, T, A), HighExpr::makeConst(5, 8));
    else if (Variant == 2)
      Effect = store(frameSlot(A, 12), HighExpr::makeConst(5, 4));
    else if (Variant == 3)
      Effect = assign(Saved, HighExpr::makeConst(5, 8));
    else if (Variant == 4) {
      Effect.Val = HighExpr::makeLoad(frameSlot(A), T);
      Effect.Val->MemoryOrdering = NdMemoryOrdering::Acquire;
    } else {
      Effect.Val = HighExpr::makeBinop(NdOp::ATOMIC_XCHG, frameSlot(A),
                                       HighExpr::makeConst(5, 8));
    }
    HighStmt Branch;
    Branch.Kind = StmtKind::If;
    Branch.Cond = parameter(0, T, A);
    Branch.Body = {Effect, store(frameSlot(A), Saved)};
    F.Body = {assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Branch,
              returning(frameSlot(A))};
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[1].Body[1].Kind, StmtKind::Store);
  }
}

TEST(HighFrameStoreForwarding, FrameCopiesKeepCapturedBitsAcrossSlotReuse) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (const bool Replace : {false, true}) {
    auto F = roundTrip(A, T);
    HighStmt Branch;
    Branch.Kind = StmtKind::If;
    Branch.Cond = parameter(0, T, A);
    if (Replace)
      Branch.Body.push_back(store(frameSlot(A, 24), HighExpr::makeConst(7, 8)));
    Branch.Body.push_back(
        store(frameSlot(A), HighExpr::makeLoad(frameSlot(A, 24), T)));
    F.Body = {store(frameSlot(A, 24), HighExpr::makeLoad(frameSlot(A), T)),
              Branch, returning(frameSlot(A))};
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[1].Body.back().Kind,
              Replace ? StmtKind::Store : StmtKind::Block);
  }
}

TEST(HighFrameStoreForwarding, BranchProofPreservesExceptionAndUnwindRegions) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    auto F = roundTrip(A, T);
    auto Saved = temporary(1, T, A);
    HighStmt Region;
    Region.Kind = Variant < 2    ? StmtKind::If
                  : Variant == 2 ? StmtKind::SEHTry
                                 : StmtKind::CxxTry;
    Region.Cond = Variant < 2 ? parameter(0, T, A) : nullptr;
    Region.Body = {store(frameSlot(A), Saved)};
    F.StructuredExceptionRegions = Variant == 0 ? 1 : 0;
    F.UnstructuredExceptionRegions = Variant == 1 ? 1 : 0;
    F.Body = {assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Region,
              returning(frameSlot(A))};
    const auto Original = F.Body[1].Body[0].StoreVal;
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[1].Kind, Region.Kind);
    EXPECT_EQ(F.Body[1].Body[0].Kind, StmtKind::Store);
    EXPECT_EQ(F.Body[1].Body[0].StoreVal, Original);
  }
}

TEST(HighFrameStoreForwarding, BranchWritebackExecutionKeepsCallEffects) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (const bool CallBeforeRestore : {false, true}) {
    auto F = roundTrip(A, T);
    F.Name = "writeback_branch";
    F.Params.push_back({"arg1", T});
    auto Saved = temporary(1, T, A);
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall("modify", 0x2000, {frameSlot(A)});
    Call.CallExpr->Type = NdType::makeVoid();
    HighStmt Branch;
    Branch.Kind = StmtKind::If;
    Branch.Cond = parameter(1, T, A);
    if (CallBeforeRestore)
      Branch.Body.push_back(Call);
    Branch.Body.push_back(store(frameSlot(A), Saved));
    F.Body = {store(frameSlot(A), parameter(0, T, A)),
              assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Branch, Call,
              returning(HighExpr::makeLoad(frameSlot(A), T))};
    for (const bool Optimize : {false, true}) {
      auto Output = F;
      if (Optimize)
        forwardPrivateFrameLoads(Output, A);
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      OS << "#include <stdint.h>\nstatic unsigned calls;\n"
            "int modify(uintptr_t address) { uint64_t *p = (uint64_t "
            "*)address; "
            "++calls; *p += 3; return 0; }\n";
      CEmitterOptions Options;
      Options.TheArch = A;
      Options.Format = BinaryFormat::COFF;
      ASSERT_TRUE(HighCEmitter().emit({Output}, OS, Options));
      OS << "\nint main(void) {\n"
            "  if (writeback_branch(17, 0) != 20 || calls != 1) return 1;\n"
            "  if (writeback_branch(23, 1) != 26 || calls != "
         << (CallBeforeRestore ? 3 : 2) << ") return 2;\nreturn 0; }\n";
      compileAndRun(Text);
    }
  }
}

TEST(HighFrameStoreForwarding, BranchAliasesUseTheirReachingFrameOffsets) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (const bool Same : {false, true}) {
    auto F = roundTrip(A, T);
    auto Base = temporary(3, T, A);
    auto Saved = temporary(1, T, A);
    HighStmt Branch;
    Branch.Kind = StmtKind::If;
    Branch.Cond = parameter(0, T, A);
    Branch.Body = {assign(Base, frameSlot(A, Same ? 16 : 24)),
                   store(Base, Saved)};
    F.Body = {assign(Base, frameSlot(A)),
              assign(Saved, HighExpr::makeLoad(Base, T)), Branch,
              returning(frameSlot(A))};
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[2].Body[1].Kind, Same ? StmtKind::Block : StmtKind::Store);
  }
}

TEST(HighFrameStoreForwarding, BranchProofDoesNotCommitAcrossCycles) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  auto F = roundTrip(A, T);
  auto Saved = temporary(1, T, A);
  HighStmt Branch;
  Branch.Kind = StmtKind::If;
  Branch.Cond = parameter(0, T, A);
  Branch.Body = {store(frameSlot(A), Saved)};
  HighStmt Again;
  Again.Kind = StmtKind::Goto;
  Again.GotoTarget = 0x1040;
  Branch.Addr = 0x1040;
  F.Body = {assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Branch, Again};
  forwardPrivateFrameLoads(F, A);
  EXPECT_EQ(F.Body[1].Body[0].Kind, StmtKind::Store);
  EXPECT_EQ(F.Body[2].GotoTarget, 0x1040u);
}

TEST(HighFrameStoreForwarding, OnlyLoopsThatRepeatStopTheBranchProof) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (const auto Kind : {StmtKind::While, StmtKind::DoWhile})
    for (unsigned Shape = 0; Shape != 3; ++Shape) {
      SCOPED_TRACE(testing::Message()
                   << (Kind == StmtKind::While ? "while" : "do") << Shape);
      auto F = roundTrip(A, T);
      F.Params.push_back({"arg1", T});
      auto Saved = temporary(1, T, A);
      HighStmt Branch;
      Branch.Kind = StmtKind::If;
      Branch.Cond = parameter(0, T, A);
      Branch.Body = {store(frameSlot(A), Saved)};
      // A constant false test and a body that always breaks never repeat;
      // a body that can fall back to its test does.
      HighStmt Loop;
      Loop.Kind = Kind;
      Loop.Cond = Shape == 0 ? HighExpr::makeConst(0, 4) : parameter(1, T, A);
      Loop.Body = {assign(temporary(2, T, A), HighExpr::makeConst(7, 8))};
      if (Shape == 1) {
        HighStmt Exit;
        Exit.Kind = StmtKind::Break;
        Loop.Body.push_back(Exit);
      }
      F.Body = {assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Branch,
                Loop, returning(frameSlot(A))};
      forwardPrivateFrameLoads(F, A);
      EXPECT_EQ(F.Body[1].Body[0].Kind,
                Shape == 2 ? StmtKind::Store : StmtKind::Block);
    }
}

TEST(HighFrameStoreForwarding, DoWhileTestKeepsTheReadAfterItsBody) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  auto F = roundTrip(A, T);
  auto Saved = temporary(1, T, A);
  HighStmt Branch;
  Branch.Kind = StmtKind::If;
  Branch.Cond = parameter(0, T, A);
  Branch.Body = {store(frameSlot(A), Saved)};
  // The body always leaves, so no cycle stops the proof. The test would read
  // the slot after the body's store, never the bits captured before the loop.
  HighStmt Exit;
  Exit.Kind = StmtKind::Break;
  HighStmt Once;
  Once.Kind = StmtKind::DoWhile;
  Once.Cond = HighExpr::makeLoad(frameSlot(A), T);
  Once.Body = {store(frameSlot(A), HighExpr::makeConst(7, 8)), Exit};
  F.Body = {assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Branch, Once,
            returning(frameSlot(A))};
  forwardPrivateFrameLoads(F, A);
  EXPECT_EQ(F.Body[1].Body[0].Kind, StmtKind::Block);
  EXPECT_TRUE(hasLoad(F.Body[2].Cond));
}

TEST(HighFrameStoreForwarding, BranchProofKeepsExtraStatementEffects) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  auto F = roundTrip(A, T);
  auto Saved = temporary(1, T, A);
  HighStmt Branch;
  Branch.Kind = StmtKind::If;
  Branch.Cond = parameter(0, T, A);
  Branch.Body = {store(frameSlot(A), Saved)};
  Branch.Body[0].Val = HighExpr::makeConst(1, 8);
  F.Body = {assign(Saved, HighExpr::makeLoad(frameSlot(A), T)), Branch,
            returning(frameSlot(A))};
  forwardPrivateFrameLoads(F, A);
  EXPECT_EQ(F.Body[1].Body[0].Kind, StmtKind::Store);
  EXPECT_NE(F.Body[1].Body[0].Val, nullptr);
}
ExprPtr wordDifference(ExprPtr Left, ExprPtr Right, unsigned Form) {
  const auto T = Left->Type;
  if (Form < 2)
    return HighExpr::makeBinop(Form == 0 ? NdOp::INT_SUB : NdOp::INT_XOR, Left,
                               Right);
  auto Negative = [&](ExprPtr V) {
    if (Form == 4)
      return HighExpr::makeUnary(NdOp::INT_NEG2, V);
    auto Factor = HighExpr::makeConst(~uint64_t(0), T->Size,
                                      ConstantAddressProvenance::Scalar);
    Factor->Type = T;
    return HighExpr::makeBinop(NdOp::INT_MULT, V, Factor);
  };
  return Form == 3 ? HighExpr::makeBinop(NdOp::INT_ADD, Left, Negative(Right))
                   : HighExpr::makeBinop(NdOp::INT_ADD, Negative(Left), Right);
}

TEST(HighSourceExpressions, WordZeroTestsBecomeEqualWidthComparisons) {
  for (uint16_t Bytes : {1, 2, 4, 8})
    for (unsigned Form = 0; Form != 5; ++Form)
      for (bool Reverse : {false, true})
        for (const auto Op : {NdOp::INT_EQUAL, NdOp::INT_NOTEQUAL}) {
          const auto T = NdType::makeInt(Bytes, true);
          auto L = parameter(0, T, Arch::X64);
          auto R = parameter(1, NdType::makeInt(Bytes, false), Arch::X64);
          auto Difference = wordDifference(L, R, Form);
          auto View = integerView(Difference, NdType::makeInt(Bytes, false));
          auto Zero = HighExpr::makeConst(0, Bytes);
          std::vector<HighStmt> Body{returning(nullptr)};
          Body[0].RetVal = HighExpr::makeBinop(Op, Reverse ? Zero : View,
                                               Reverse ? View : Zero);
          ASSERT_TRUE(simplifyAllExprs(Body));
          const auto &Result = Body[0].RetVal;
          ASSERT_EQ(Result->Kind, ExprKind::BinOp);
          ASSERT_EQ(Result->Op, Op);
          for (const auto &Operand : Result->Operands) {
            ASSERT_TRUE(Operand->Type);
            EXPECT_EQ(Operand->Type->Size, Bytes);
            if (Bytes < 4)
              EXPECT_FALSE(Operand->Type->IsSigned);
            EXPECT_TRUE(Operand->Kind == ExprKind::Var ||
                        Operand->Kind == ExprKind::Cast);
          }
          // Another use still observes the original arithmetic word.
          EXPECT_EQ(Difference->Kind, ExprKind::BinOp);
        }
}

TEST(HighSourceExpressions, WordZeroTestsPreserveWidthsAndEffects) {
  const auto T = NdType::makeInt(8, false);
  for (unsigned Case = 0; Case != 10; ++Case) {
    SCOPED_TRACE(Case);
    auto L = parameter(0, T, Arch::X64);
    auto R = parameter(1, T, Arch::X64);
    auto Difference = wordDifference(L, R, 2);
    ExprPtr Input = Difference;
    auto Zero = HighExpr::makeConst(0, 8);
    if (Case == 0)
      Input = integerView(Difference, NdType::makeInt(4, false));
    else if (Case == 1)
      Input = HighExpr::makeBitCast(Difference, NdType::makeFloat(8));
    else if (Case == 2)
      Difference->Operands.push_back(HighExpr::makeConst(7, 8));
    else if (Case == 3)
      Difference->Operands[0]->Operands[1]->ConstProvenance =
          ConstantAddressProvenance::CodeAddress;
    else if (Case == 4)
      Difference->Operands[0]->Operands[1]->ConstVal = 3;
    else if (Case == 5)
      Zero = HighExpr::makeConst(0, 4);
    else if (Case == 6) {
      auto Load = HighExpr::makeLoad(L, T);
      Load->MemoryOrdering = NdMemoryOrdering::Acquire;
      Difference->Operands[0]->Operands[0] = Load;
    } else if (Case == 7)
      Difference->IntrinsicOutputs = {temporary(9, T, Arch::X64)->Var};
    else if (Case == 8)
      Input = integerView(Difference, NdType::makeInt(16, false));
    else
      Difference->Operands[0] = HighExpr::makeUnary(NdOp::INT_NEGATE, L);
    std::vector<HighStmt> Body{
        returning(HighExpr::makeBinop(NdOp::INT_EQUAL, Input, Zero))};
    simplifyAllExprs(Body);
    ASSERT_EQ(Body[0].RetVal->Operands.size(), 2u);
    // No unproved comparison of the two original parameters.
    EXPECT_EQ(Body[0].RetVal->Operands[1], Zero);
  }
}

TEST(HighSourceExpressions, WordZeroTestsExecuteAtIntegerBoundaries) {
  std::string Source;
  std::vector<std::string> Checks;
  for (uint16_t Bytes : {1, 2, 4, 8})
    for (unsigned Form = 0; Form != 5; ++Form)
      for (bool Equal : {false, true}) {
        const auto T = NdType::makeInt(Bytes, true);
        const auto U = NdType::makeInt(Bytes, false);
        HighFunc F;
        const auto Suffix = std::to_string(Bytes) + "_" + std::to_string(Form) +
                            (Equal ? "_eq" : "_ne");
        F.Params = {{"arg0", T}, {"arg1", U}};
        F.ReturnType = NdType::makeInt(1, false);
        auto Difference = wordDifference(parameter(0, T, Arch::X64),
                                         parameter(1, U, Arch::X64), Form);
        F.Body = {returning(HighExpr::makeBinop(
            Equal ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL,
            HighExpr::makeConst(0, Bytes), integerView(Difference, U)))};
        CEmitterOptions Options;
        Options.TheArch = Arch::X64;
        for (bool Simplified : {false, true}) {
          F.Name = std::string(Simplified ? "after_" : "before_") + Suffix;
          if (Simplified)
            ASSERT_TRUE(simplifyAllExprs(F.Body));
          llvm::raw_string_ostream Out(Source);
          ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
        }
        const auto Width = std::to_string(Bytes * 8);
        const auto Arguments = "((int" + Width + "_t)x,(uint" + Width + "_t)y)";
        Checks.push_back("if (before_" + Suffix + Arguments + " != after_" +
                         Suffix + Arguments + " || after_" + Suffix +
                         Arguments + " != ((uint" + Width + "_t)x " +
                         (Equal ? "==" : "!=") + " (uint" + Width +
                         "_t)y)) return 1;\n");
      }
  Source += R"(
static int check(uint64_t x, uint64_t y) {
)";
  for (const auto &Check : Checks)
    Source += Check;
  Source += R"(
  return 0;
}
int main(void) {
  uint64_t values[]={0,1,127,128,255,256,32767,32768,65535,65536,
    UINT64_C(0x7fffffff),UINT64_C(0x80000000),UINT64_C(0xffffffff),
    UINT64_C(0x100000000),UINT64_C(0x7fffffffffffffff),
    UINT64_C(0x8000000000000000),UINT64_MAX};
  for (unsigned i=0;i<sizeof(values)/sizeof(values[0]);++i)
    for (unsigned j=0;j<sizeof(values)/sizeof(values[0]);++j)
      if (check(values[i],values[j])) return 2;
  for (uint64_t i=0;i<256;++i)
    for (uint64_t j=0;j<256;++j)
      if (check(i,j)) return 3;
  return 0;
}
)";
  compileAndRun(Source);
}

TEST(HighSourceExpressions, ZeroTestsKeepTruncationButDropOuterExtensions) {
  const auto T = NdType::makeInt(8, false);
  const auto Narrow = NdType::makeInt(4, true);
  for (auto Op : {NdOp::INT_ZEXT, NdOp::INT_SEXT}) {
    HighFunc F;
    F.Name = "low_word_zero";
    F.Params = {{"arg0", T}};
    F.ReturnType = NdType::makeInt(1, false);
    auto Low = integerView(parameter(0, T, Arch::X64), Narrow);
    auto Extended = HighExpr::makeUnary(Op, Low);
    Extended->Type = T;
    F.Body = {returning(HighExpr::makeBinop(NdOp::INT_EQUAL, Extended,
                                            HighExpr::makeConst(0, 8)))};
    ASSERT_TRUE(simplifyAllExprs(F.Body));
    EXPECT_EQ(F.Body[0].RetVal->Operands[0], Low);
    EXPECT_EQ(F.Body[0].RetVal->Operands[1]->Type->Size, 4u);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
    Source += R"(
int main(void) {
  return !low_word_zero(0) || !low_word_zero(UINT64_C(0x100000000)) ||
    low_word_zero(UINT64_C(0x80000000)) || low_word_zero(UINT64_MAX);
}
)";
    compileAndRun(Source);
  }
}

TEST(HighSourceExpressions, DifferenceComparisonsKeepEveryCallEvaluation) {
  std::string Source;
  HighFunc F;
  F.ReturnType = NdType::makeInt(1, false);
  auto Call = HighExpr::makeCall("observe_word", 0x2000, {});
  Call->Type = NdType::makeInt(8, false);
  F.Body = {returning(HighExpr::makeBinop(NdOp::INT_NOTEQUAL,
                                          wordDifference(Call, Call, 2),
                                          HighExpr::makeConst(0, 8)))};
  for (bool Simplified : {false, true}) {
    F.Name = Simplified ? "after_calls" : "before_calls";
    if (Simplified)
      ASSERT_TRUE(simplifyAllExprs(F.Body));
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  }
  Source += R"(
static unsigned calls;
int64_t observe_word(void) { ++calls; return 6; }
int main(void) {
  if (before_calls() || calls!=2) return 1;
  if (after_calls() || calls!=4) return 2;
  return 0;
}
)";
  compileAndRun(Source);
}

TEST(HighFrameStoreForwarding, CapturedCallResultReloadsAcrossABranch) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  for (bool Clobber : {false, true}) {
    auto F = roundTrip(A, T);
    auto Captured = temporary(20, T, A);
    auto Call = HighExpr::makeCall("produce", 0x2000, {});
    Call->Type = T;
    HighStmt Branch;
    Branch.Kind = StmtKind::If;
    Branch.Cond = parameter(0, T, A);
    if (Clobber)
      Branch.Body = {store(frameSlot(A), HighExpr::makeConst(77, 8))};
    F.Body = {assign(Captured, Call), store(frameSlot(A), Captured), Branch,
              returning(HighExpr::makeLoad(frameSlot(A), T))};
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(hasLoad(F.Body.back().RetVal), Clobber);
    EXPECT_EQ(F.Body[0].Val, Call);
  }
}

TEST(HighFrameStoreForwarding, CapturedReloadDoesNotReplayAnExternalRead) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  HighFunc F;
  F.Name = "captured_load";
  F.FrameSize = 64;
  F.ReturnType = T;
  F.Params = {{"arg0", NdType::makePtr(T)}, {"arg1", T}};
  auto Captured = temporary(20, T, A);
  HighStmt Branch;
  Branch.Kind = StmtKind::If;
  Branch.Cond = parameter(1, T, A);
  Branch.Body = {
      store(parameter(0, NdType::makePtr(T), A), HighExpr::makeConst(77, 8))};
  F.Body = {assign(Captured,
                   HighExpr::makeLoad(parameter(0, NdType::makePtr(T), A), T)),
            store(frameSlot(A), Captured), Branch,
            returning(HighExpr::makeLoad(frameSlot(A), T))};
  // A possible aliasing external write invalidates the frame proof. Either
  // way the initial external read must remain a captured observation.
  forwardPrivateFrameLoads(F, A);
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = A;
  ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  Source += R"(
int main(void) {
  uint64_t x=11;
  if (captured_load(&x,1)!=11 || x!=77) return 1;
  x=19;
  return captured_load(&x,0)!=19 || x!=19;
}
)";
  compileAndRun(Source);
}

TEST(HighFrameStoreForwarding, OverwritesMustCoverEverySourcePath) {
  for (const auto A : Architectures) {
    const auto T = NdType::makeInt(4, false);
    for (unsigned Variant = 0; Variant != 5; ++Variant) {
      SCOPED_TRACE(static_cast<int>(A));
      SCOPED_TRACE(Variant);
      auto F = roundTrip(A, T);
      HighStmt Branch;
      Branch.Kind = Variant == 1 ? StmtKind::If : StmtKind::IfElse;
      Branch.Cond = parameter(0, T, A);
      Branch.Body = {store(frameSlot(A), HighExpr::makeConst(11, 4))};
      if (Variant != 1)
        Branch.ElseBody = {store(frameSlot(A), HighExpr::makeConst(12, 4))};
      if (Variant == 2) {
        HighStmt Call;
        Call.Kind = StmtKind::Call;
        Call.CallExpr = HighExpr::makeCall("observe", 0x2000, {frameSlot(A)});
        Branch.Body.insert(Branch.Body.begin(), Call);
      }
      if (Variant == 3)
        Branch.Body[0].StoreVal = HighExpr::makeConst(11, 2);
      if (Variant == 4)
        Branch.Body[0].MemoryOrdering =
            NdMemoryOrdering::SequentiallyConsistent;
      F.Body.insert(F.Body.begin() + 1, Branch);
      ASSERT_TRUE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
      forwardPrivateFrameLoads(F, A);
      EXPECT_EQ(F.Body[0].Kind == StmtKind::Block, Variant == 0);
    }
  }
}

TEST(HighFrameStoreForwarding, DeadUnknownSpillsDisappearOnlyBeforeOverwrite) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  auto F = roundTrip(A, T);
  F.Name = "overwritten_spill";
  auto Unknown = temporary(22, T, A);
  Unknown->Var.Kind = MedVar::Reg;
  Unknown->Var.RegOff = x86reg::RDI;
  F.Body[0].StoreVal = Unknown;
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Cond = parameter(0, T, A);
  Branch.Body = {store(frameSlot(A), HighExpr::makeConst(11, 8))};
  Branch.ElseBody = {store(frameSlot(A), HighExpr::makeConst(12, 8))};
  F.Body.insert(F.Body.begin() + 1, Branch);
  ASSERT_TRUE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
  forwardPrivateFrameLoads(F, A);
  ASSERT_EQ(F.Body[0].Kind, StmtKind::Block);
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = A;
  ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  EXPECT_EQ(Source.find("unknown register"), std::string::npos) << Source;
  Source += R"(
int main(void) {
  return overwritten_spill(0)!=12 || overwritten_spill(1)!=11;
}
)";
  compileAndRun(Source);
}

TEST(HighFrameStoreForwarding, RemovedWritebacksCannotKillTheirProducer) {
  for (const auto A : Architectures) {
    const auto T = NdType::makeInt(4, false);
    auto F = roundTrip(A, T);
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Cond = parameter(0, T, A);
    Branch.Body = {store(frameSlot(A), parameter(0, T, A))};
    Branch.ElseBody = Branch.Body;
    auto Observe = HighExpr::makeCall("observe", 0x2000, {frameSlot(A)});
    Observe->Type = T;
    F.Body = {store(frameSlot(A), parameter(0, T, A)), Branch,
              returning(Observe)};
    forwardPrivateFrameLoads(F, A);
    EXPECT_EQ(F.Body[0].Kind, StmtKind::Store);
    EXPECT_EQ(F.Body[1].Body[0].Kind, StmtKind::Block);
    EXPECT_EQ(F.Body[1].ElseBody[0].Kind, StmtKind::Block);
  }
}

TEST(HighFrameStoreForwarding, PointerBitViewsKeepCapturedParameterValues) {
  const auto A = Arch::X64;
  const auto Integer = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(Integer);
  for (bool Reassigned : {false, true}) {
    auto F = roundTrip(A, Integer);
    F.Name = "captured_parameter";
    F.FrameSize = 0;
    F.Params = {{"arg0", Pointer}, {"arg1", Pointer}};
    auto Alias = temporary(20, Integer, A);
    auto View = std::make_shared<HighExpr>();
    View->Kind = ExprKind::Cast;
    View->Type = View->CastTo = Integer;
    View->Operands = {parameter(0, Pointer, A)};
    F.Body = {assign(Alias, View)};
    if (Reassigned)
      F.Body.push_back(
          assign(parameter(0, Pointer, A), parameter(1, Pointer, A)));
    F.Body.push_back(store(Alias, HighExpr::makeConst(42, 8)));
    F.Body.push_back(returning(HighExpr::makeConst(0, 8)));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions Options;
    Options.TheArch = A;
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
    Source += R"(
int main(void) {
  uint64_t first=11,second=23;
  captured_parameter(&first,&second);
  return first!=42 || second!=23;
})";
    compileAndRun(Source);
  }
}
TEST(HighSourceExpressions, PointerBitViewsKeepTheCapturedLocal) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  const auto P = NdType::makePtr(T);
  for (bool Reassigned : {false, true}) {
    HighFunc F;
    F.Name = "pointer_view";
    F.ReturnType = T;
    F.Params = {{"arg0", P}, {"arg1", P}};
    auto Captured = temporary(20, P, A);
    auto View = integerView(parameter(0, P, A), T);
    View = integerView(View, NdType::makeInt(8, true));
    F.Body = {assign(Captured, View)};
    if (Reassigned)
      F.Body.push_back(assign(parameter(0, P, A), parameter(1, P, A)));
    F.Body.push_back(store(Captured, HighExpr::makeConst(42, 8)));
    F.Body.push_back(returning(HighExpr::makeConst(0, 8)));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions Options;
    Options.TheArch = A;
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
    if (Reassigned)
      EXPECT_NE(Source.find(" = arg0;"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("(uintptr_t)((int64_t)"), std::string::npos)
        << Source;
    Source += R"(
int main(void) {
  uint64_t first=11,second=23;
  pointer_view(&first,&second);
  return first!=42 || second!=23;
}
)";
    compileAndRun(Source);
  }
}
TEST(HighSourceExpressions,
     PointerBitViewsKeepNarrowingAndExplicitTypeChanges) {
  const auto T = NdType::makeInt(8, false);
  const auto P = NdType::makePtr(T);
  for (unsigned Case = 0; Case != 3; ++Case) {
    HighFunc F;
    F.Name = "pointer_view_boundary";
    F.ReturnType = T;
    F.Params = {{"arg0", P}};
    const auto Intermediate = Case == 0   ? NdType::makeInt(4, false)
                              : Case == 1 ? NdType::makeFloat(8)
                                          : NdType::makePtr(NdType::makeInt(1));
    auto View = integerView(parameter(0, P, Arch::X64), Intermediate);
    auto Captured = temporary(20, P, Arch::X64);
    F.Body = {assign(Captured, integerView(View, T)),
              returning(integerView(Captured, T))};
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
    EXPECT_EQ(Source.find(" = arg0;"), std::string::npos) << Source;
  }
}
HighFunc guardedEncodedAddress(bool Equal = false) {
  const auto T = NdType::makeInt(8, false);
  const auto U32 = NdType::makeInt(4, false);
  const auto Literal = [](uint64_t V) {
    return HighExpr::makeConst(V, 8, ConstantAddressProvenance::Scalar);
  };
  auto Q = parameter(0, T, Arch::X64);
  auto Bits = HighExpr::makeBinop(NdOp::INT_XOR, Q, Literal(0x27));
  Bits->Type = T;
  auto Address = HighExpr::makeBinop(NdOp::INT_ADD, Bits,
                                     Literal(UINT64_C(0xffffffff00000000)));
  Address->Type = T;
  HighStmt Guard;
  Guard.Kind = Equal ? StmtKind::IfElse : StmtKind::If;
  Guard.Cond = HighExpr::makeBinop(Equal ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL,
                                   Q, Literal(UINT64_C(0x100000008) ^ 0x27));
  const auto Read = returning(HighExpr::makeLoad(Address, U32));
  if (Equal) {
    Guard.Body = {returning(HighExpr::makeConst(0, 4))};
    Guard.ElseBody = {Read};
  } else {
    Guard.Body = {Read};
  }
  HighFunc F;
  F.Name = "guarded_address";
  F.ReturnType = U32;
  F.Params = {{"arg0", T}};
  F.Body = {Guard, returning(HighExpr::makeConst(0, 4))};
  return F;
}

TEST(HighSourceExpressions, GuardedAddressKeepsTheDecodedBaseAndFieldOffset) {
  std::string Text;
  for (bool Equal : {false, true}) {
    auto F = guardedEncodedAddress(Equal);
    for (bool Named : {false, true}) {
      F.Name = std::string(Named ? "after_address" : "before_address") +
               (Equal ? "_eq" : "_ne");
      if (Named) {
        ASSERT_TRUE(nameRepeatedValues(F));
        ASSERT_EQ(F.Body.front().Kind, StmtKind::Assign);
        EXPECT_TRUE(F.Body.front().KeepsName);
        const auto &Guard = F.Body[1];
        const auto &Arm = Equal ? Guard.ElseBody : Guard.Body;
        const auto &Address = Arm.front().RetVal->Operands[0];
        ASSERT_EQ(Address->Kind, ExprKind::BinOp);
        ASSERT_EQ(Address->Operands.size(), 2u);
        EXPECT_EQ(Address->Operands[1]->ConstVal, 8u);
      }
      llvm::raw_string_ostream Out(Text);
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
    }
  }
  Text += R"(
int main(void) {
  uint32_t words[]={0,UINT32_MAX,0x80000000u,0x12345678u,7,255,1,42};
  for (unsigned i=0;i<6;++i) {
    uint64_t q=((uint64_t)(uintptr_t)&words[i]+UINT64_C(0x100000008))^0x27;
    if (before_address_ne(q)!=words[i+2] || after_address_ne(q)!=words[i+2] ||
        before_address_eq(q)!=words[i+2] || after_address_eq(q)!=words[i+2])
      return 1;
  }
  uint64_t null_q=UINT64_C(0x100000008)^0x27;
  return before_address_ne(null_q) || after_address_ne(null_q) ||
         before_address_eq(null_q) || after_address_eq(null_q);
}
)";
  compileAndRun(Text);
}

TEST(HighSourceExpressions, GuardedAddressNeedsStableCompleteScalarBits) {
  const auto T = NdType::makeInt(8, false);
  for (unsigned Variant = 0; Variant != 6; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = guardedEncodedAddress();
    auto &Guard = F.Body.front();
    auto &Address = Guard.Body.front().RetVal->Operands[0];
    if (Variant == 0) {
      Guard.Body.insert(Guard.Body.begin(), assign(parameter(0, T, Arch::X64),
                                                   HighExpr::makeConst(7, 8)));
    } else if (Variant == 1) {
      Address->Operands[0]->Operands[1]->ConstProvenance =
          ConstantAddressProvenance::CodeAddress;
    } else if (Variant == 2) {
      auto Low = integerView(Address->Operands[0], NdType::makeInt(4, false));
      auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, Low);
      Extended->Type = T;
      Address->Operands[0] = Extended;
    } else if (Variant == 3) {
      Address->Operands[1] =
          HighExpr::makeConst(8, 8, ConstantAddressProvenance::Scalar);
    } else if (Variant == 4) {
      F.Params.push_back({"arg1", T});
      Address->Operands[0]->Operands[0] = parameter(1, T, Arch::X64);
    } else {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = Guard.Body.front().Addr = 0x1040;
      F.Body.insert(F.Body.begin(), Jump);
    }
    EXPECT_FALSE(nameRepeatedValues(F));
  }
}
TEST(HighSourceExpressions, CallbackDeclaratorsBorrowIncompleteRecords) {
  const auto Record = NdType::makeNamedRecord("Context", 24);
  const auto Pointer = NdType::makePtr(Record);
  const auto Callback =
      NdType::makePtr(NdType::makeFunc(NdType::makeVoid(), {Pointer}));
  EXPECT_EQ(declarationToC(Callback, "visit"), "void (*visit)(Context*)");
  const auto ByValue =
      NdType::makePtr(NdType::makeFunc(NdType::makeVoid(), {Record}));
  EXPECT_EQ(declarationToC(ByValue, "by_value"), "void (*by_value)(Context)");
  compileAndRun("typedef struct Context Context;\n" +
                declarationToC(Callback, "visit") + ";\n" +
                declarationToC(ByValue, "by_value") +
                ";\nint main(void) { return visit!=0 || by_value!=0; }\n");
}

TEST(HighSourceExpressions, AGuardedSentinelTestsTheWordJustRead) {
  const auto A = Arch::X64;
  const auto U = NdType::makeInt(8, false);
  auto Example = [&] {
    HighFunc F;
    F.Params = {{"arg0", U}, {"arg1", U}, {"arg2", U}, {"arg3", U}};
    F.ReturnsNoValue = true;
    F.ReturnType = NdType::makeVoid();
    auto Out = parameter(0, U, A);
    auto Value = temporary(4, U, A);
    auto Index = temporary(5, U, A);
    auto Next = temporary(6, U, A);
    // Phi elimination used the same source local for the initial item
    // and for the distinct SSA definition on the backedge.
    auto Again = temporary(7, U, A);
    Value->Var.RenameTag = Again->Var.RenameTag = 1;
    Index->Var.Kind = MedVar::Reg;
    Index->Var.RenameTag = 0;
    auto Zero = HighExpr::makeConst(0, 8);
    auto One = HighExpr::makeConst(1, 8);
    auto Guard = [&](ExprPtr V, std::vector<HighStmt> Arm) {
      HighStmt S;
      S.Kind = StmtKind::If;
      S.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, V, Zero);
      S.Body = std::move(Arm);
      return S;
    };
    auto Init = assign(Index, Zero);
    Init.IsPhiCopy = true;
    HighStmt Loop;
    Loop.Kind = StmtKind::DoWhile;
    Loop.LoopHeaderAddr = 0x220;
    Loop.Cond = HighExpr::makeUnary(
        NdOp::BOOL_NOT, HighExpr::makeBinop(NdOp::INT_EQUAL, Next, Zero));
    Loop.Body = {assign(Index, HighExpr::makeBinop(NdOp::INT_ADD, Index, One)),
                 store(Out, Index),
                 assign(Next, HighExpr::makeBinop(NdOp::INT_SUB, Value, One)),
                 assign(Again, Next)};
    auto Walk = Guard(Value, {Init, Loop, returning(nullptr)});
    Walk.Addr = 0x210;
    auto Ready =
        Guard(parameter(2, U, A), {assign(Value, parameter(3, U, A)), Walk});
    auto Outer = Guard(parameter(1, U, A), {Ready, returning(nullptr)});
    F.Body = {Outer, store(Out, HighExpr::makeConst(42, 8)),
              returning(nullptr)};
    return F;
  };
  std::string Source;
  for (bool Rewrite : {false, true}) {
    auto F = Example();
    F.Name = Rewrite ? "pretested" : "guarded";
    if (Rewrite) {
      unsigned Moves = 0;
      ASSERT_TRUE(recoverHighSourceRegions(
          F, [&](const HighStmt &From, const HighStmt &To) {
            EXPECT_EQ(From.sourceAddress(), 0x210u);
            EXPECT_EQ(To.sourceAddress(), From.sourceAddress());
            EXPECT_EQ(To.LoopHeaderAddr, 0x220u);
            ++Moves;
          }));
      EXPECT_EQ(Moves, 1u);
      ASSERT_EQ(F.Body.size(), 6u);
      EXPECT_EQ(F.Body[4].Kind, StmtKind::While);
      EXPECT_FALSE(recoverHighSourceRegions(F));
    }
    CEmitterOptions Options;
    Options.TheArch = A;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  }
  compileAndRun(Source + R"(
int main(void) {
  for (unsigned a=0;a<2;++a) for (unsigned b=0;b<2;++b)
    for (unsigned n=0;n<8;++n) {
      uint64_t x=97, y=97;
      guarded((uintptr_t)&x,a,b,n);
      pretested((uintptr_t)&y,a,b,n);
      if (x!=y || x!=(!a ? 42 : b && n ? n : 97)) return 1;
    }
  return 0;
}
)");
  for (int I = 0; I < 9; ++I) {
    auto F = Example();
    auto &Head = F.Body.front().Body.front().Body.back();
    auto &Init = Head.Body.front();
    auto &Loop = Head.Body[1];
    switch (I) {
    case 0:
      Loop.Body.back().Val = Init.Dst;
      break;
    case 1:
      Loop.Body.front().Kind = StmtKind::Continue;
      break;
    case 2:
      Init.Dst = Loop.Body.back().Dst;
      break;
    case 3:
      F.Body.front().Body.insert(F.Body.front().Body.begin() + 1, F.Body[1]);
      break;
    case 4:
      Loop.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Loop.Cond);
      break;
    case 5:
      Init.IsPhiCopy = false;
      break;
    case 7:
      Loop.Body.back().Dst->Var.RenameTag = 2;
      break;
    case 8:
      Loop.Body.back().Dst->Var.Size = 4;
      break;
    case 6:
      Head.Body.back().RetVal = HighExpr::makeConst(1, 8);
      break;
    }
    EXPECT_FALSE(recoverHighSourceRegions(F)) << I;
  }
}

TEST(HighSourceExpressions, AGuardedCursorKeepsTheFinalStoreOnZeroTrips) {
  const auto A = Arch::X64;
  const auto U = NdType::makeInt(8, false);
  const auto I = NdType::makeInt(8, true);
  const auto P = NdType::makePtr();
  auto Example = [&](uint16_t Width = 2) {
    HighFunc F;
    F.Params = {{"arg0", P}, {"arg1", I}};
    F.ReturnType = U;
    auto Base = parameter(0, P, A);
    auto N = parameter(1, I, A);
    auto Limit = temporary(3, U, A);
    auto Cursor = temporary(4, U, A);
    auto Step = HighExpr::makeConst(Width, 8);
    auto Zero = HighExpr::makeConst(0, 8);
    auto Stop = [&](ExprPtr Address) {
      return store(HighExpr::makeBitCast(Address, U),
                   HighExpr::makeConst(0, Width));
    };
    HighStmt Guard;
    Guard.Kind = StmtKind::If;
    Guard.Addr = 0x1020;
    Guard.Cond = HighExpr::makeBinop(NdOp::INT_SLESSEQUAL, N, Zero);
    Guard.Body = {Stop(Base), returning(Zero)};
    auto Size = Width == 1 ? N : HighExpr::makeBinop(NdOp::INT_MULT, N, Step);
    auto End = assign(Limit, HighExpr::makeBinop(NdOp::INT_ADD, Base, Size));
    auto Init = assign(Cursor, Base);
    Init.IsPhiCopy = true;
    HighStmt Loop;
    Loop.Kind = StmtKind::DoWhile;
    Loop.LoopHeaderAddr = 0x1040;
    Loop.Cond = HighExpr::makeUnary(
        NdOp::BOOL_NOT, HighExpr::makeBinop(NdOp::INT_EQUAL, Cursor, Limit));
    Loop.Body = {
        assign(Cursor, HighExpr::makeBinop(NdOp::INT_ADD, Cursor, Step)),
        store(HighExpr::makeBinop(NdOp::INT_SUB, Cursor, Step),
              HighExpr::makeConst(42, Width))};
    F.Body = {Guard, End, Init, Loop, Stop(Limit), returning(Zero)};
    return F;
  };
  std::string Source;
  for (uint16_t Width : {1, 2}) {
    for (bool Rewrite : {false, true}) {
      auto F = Example(Width);
      F.Name = (Rewrite ? "fill_after" : "fill_before") + std::to_string(Width);
      if (Rewrite) {
        unsigned Moves = 0;
        ASSERT_TRUE(recoverHighSourceRegions(
            F, [&](const HighStmt &From, const HighStmt &To) {
              EXPECT_EQ(From.sourceAddress(), 0x1020u);
              EXPECT_EQ(To.sourceAddress(), From.sourceAddress());
              EXPECT_EQ(To.LoopHeaderAddr, 0x1040u);
              ++Moves;
            }));
        EXPECT_EQ(Moves, 1u);
        ASSERT_EQ(F.Body.size(), 4u);
        EXPECT_EQ(F.Body[1].Kind, StmtKind::While);
        EXPECT_FALSE(recoverHighSourceRegions(F));
      }
      CEmitterOptions Options;
      Options.TheArch = A;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
    }
  }
  compileAndRun(Source + R"(
int main(void) {
  for (int n=-3;n<15;++n) {
    uint16_t x[16], y[16];
    uint8_t p[16], q[16];
    for (int i=0;i<16;++i) x[i]=y[i]=p[i]=q[i]=17;
    if (fill_before1(p,n) || fill_after1(q,n) ||
        fill_before2(x,n) || fill_after2(y,n)) return 1;
    for (int i=0;i<16;++i) {
      int expected = i<n ? 42 : i==(n>0?n:0) ? 0 : 17;
      if (x[i]!=expected || y[i]!=expected ||
          p[i]!=expected || q[i]!=expected) return 2;
    }
  }
  return 0;
}
)");
  for (unsigned Variant = 0; Variant < 9; ++Variant) {
    auto F = Example();
    auto &Loop = F.Body[3];
    switch (Variant) {
    case 0:
      Loop.Body[0].Val->Operands[1] = HighExpr::makeConst(1, 8);
      break;
    case 1:
      F.Body[1].Val->Operands[1]->Operands[1]->ConstVal = 4;
      break;
    case 2:
      F.Body.front().Body.front().StoreVal = HighExpr::makeConst(1, 2);
      break;
    case 3:
      Loop.Body.back().StoreVal = F.Body[1].Dst;
      break;
    case 4:
      F.Body[4].ObservedStore = true;
      break;
    case 5:
      Loop.Body.push_back(Loop.Body.front());
      break;
    case 6:
      F.Body.back().RetVal = HighExpr::makeConst(1, 8);
      break;
    case 7:
      Loop.Body.back().StoreAddr->Operands[1] = HighExpr::makeConst(1, 8);
      break;
    case 8:
      Loop.Body.insert(
          Loop.Body.begin(),
          assign(F.Body.front().Cond->Operands[0], HighExpr::makeConst(3, 8)));
      break;
    }
    EXPECT_FALSE(recoverHighSourceRegions(F)) << Variant;
  }
}

TEST(HighSourceExpressions, LoopAndNestedGuardsReuseClonedReturns) {
  const auto T = NdType::makeInt(4, false);
  auto Param = [&](int I) { return parameter(I, T, Arch::ARM); };
  auto Result = temporary(9, T, Arch::ARM);
  Result->Var.Kind = MedVar::Reg;
  Result->Var.RegOff = 50009;
  auto Finish = [&](unsigned N) {
    auto E = HighExpr::makeCall("finish", 0x2000, {Param(N)});
    E->Type = T;
    E->CallSiteAddr = 0x1050;
    return std::vector<HighStmt>{assign(Result, E), returning(Result)};
  };
  auto Example = [&] {
    HighStmt End;
    End.Kind = StmtKind::If;
    End.Cond = Param(1);
    End.Body = Finish(0);
    End.Body.front().Addr = 0x1050;
    End.Body.back().Addr = 0x1054;
    HighStmt Empty;
    Empty.Kind = StmtKind::If;
    Empty.Cond = Param(2);
    Empty.Body.emplace_back().Kind = StmtKind::Break;
    HighStmt Retry;
    Retry.Kind = StmtKind::While;
    Retry.Cond = HighExpr::makeConst(1, 1);
    Retry.Body = {End, Empty, store(Param(0), Param(3))};
    HighFunc F;
    F.Body = Finish(0);
    F.Body.insert(F.Body.begin(), Retry);
    return F;
  };
  auto F = Example();
  ASSERT_TRUE(foldDuplicateTerminalContinuations(F));
  ASSERT_EQ(F.Body.size(), 3u);
  ASSERT_EQ(F.Body.front().Body.front().Body.size(), 1u);
  EXPECT_EQ(F.Body.front().Body.front().Body.front().Kind, StmtKind::Break);
  EXPECT_EQ(F.Body[1].Addr, 0x1050u);
  EXPECT_EQ(F.Body[1].Val->CallSiteAddr, 0x1050u);
  EXPECT_EQ(F.Body.back().Addr, 0x1054u);
  EXPECT_FALSE(foldDuplicateTerminalContinuations(F));

  auto Latch = Example();
  auto &Steps = Latch.Body.front().Body;
  Steps[1].Body = {Steps.back()};
  Steps.back() = {};
  Steps.back().Kind = StmtKind::Break;
  EXPECT_TRUE(foldDuplicateTerminalContinuations(Latch));
  EXPECT_EQ(Steps.front().Body.front().Kind, StmtKind::Break);

  for (int Variant : {0, 1, 2, 3, 4, 5}) {
    auto G = Example();
    if (Variant == 0)
      G.Body[1].Val->Operands[0] = Param(1);
    if (Variant == 1)
      G.Body.front().Body[0].Body[0].LeavesTry = true;
    if (Variant == 2) {
      auto &Jump = G.Body.front().Body.emplace_back();
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = 0x1050;
    }
    if (Variant == 3)
      G.Body[1].Val->CallSiteAddr = 0x2000;
    if (Variant == 4)
      G.Body[1].Addr = 0x1080;
    if (Variant == 5)
      G.Body[1].IsPhiCopy = true;
    EXPECT_FALSE(foldDuplicateTerminalContinuations(G)) << Variant;
  }
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Cond = Param(2);
  Inner.Body = {assign(Result, Param(0)), returning(Result)};
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Cond = Param(1);
  Outer.Body = {Inner};
  Outer.ElseBody = Inner.Body;
  F.Body = {Outer};
  ASSERT_TRUE(foldDuplicateTerminalContinuations(F));
  EXPECT_EQ(F.Body[0].Kind, StmtKind::If);
  ASSERT_EQ(F.Body[0].Cond->Op, NdOp::BOOL_OR);
  ASSERT_EQ(F.Body[0].Cond->Operands.size(), 2u);
  const auto &Miss = F.Body[0].Cond->Operands.front();
  ASSERT_EQ(Miss->Op, NdOp::BOOL_NOT);
  EXPECT_TRUE(Miss->Operands.front()->structuralEq(*Param(1)));
  EXPECT_TRUE(F.Body[0].Cond->Operands[1]->structuralEq(*Param(2)));
  EXPECT_TRUE(F.Body[0].ElseBody.empty());
  EXPECT_EQ(F.Body[0].Body.size(), 2u);
  EXPECT_FALSE(foldDuplicateTerminalContinuations(F));
  Outer.Body.front().Body[0].Val = Param(3);
  F.Body = {Outer};
  EXPECT_FALSE(foldDuplicateTerminalContinuations(F));
}

TEST(HighSourceExpressions, CompoundInputGuardsKeepTheirShortCircuit) {
  const auto Word = NdType::makeInt(4, false);
  const auto Arg = parameter(0, Word, Arch::X64);
  const auto Empty =
      HighExpr::makeBinop(NdOp::INT_EQUAL, Arg, HighExpr::makeConst(0, 4));
  auto Example = [&] {
    HighStmt A;
    A.Kind = StmtKind::If;
    A.Addr = 0x1200;
    A.Cond = Empty;
    A.Body = {returning(HighExpr::makeConst(7, 4))};
    A.Body.front().Addr = 0x1400;
    auto B = A;
    B.Addr = 0x1210;
    B.Body.front().Addr = 0;
    auto Many =
        HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Arg, HighExpr::makeConst(1, 4));
    auto Invalid = HighExpr::makeCall("invalid_input", 0x2000, {Arg});
    Invalid->Type = Word;
    B.Cond = HighExpr::makeBinop(NdOp::BOOL_AND, Many, Invalid);
    HighFunc F;
    F.Name = "check_input";
    F.Entry = 0x1200;
    F.ReturnType = Word;
    F.Params = {{"arg0", Word}};
    F.Body = {A, B, returning(Arg)};
    return F;
  };
  auto F = Example();
  std::vector<va_t> Moved;
  auto Observe = [&](const HighStmt &From, const HighStmt &To) {
    Moved.push_back(From.sourceAddress());
    EXPECT_EQ(To.Cond->Op, NdOp::BOOL_OR);
    ASSERT_LE(Moved.size(), To.Cond->Operands.size());
    EXPECT_EQ(From.Cond, To.Cond->Operands[Moved.size() - 1]);
  };
  ASSERT_TRUE(recoverHighSourceRegions(F, Observe));
  EXPECT_EQ(Moved, (std::vector<va_t>{0x1200, 0x1210}));
  ASSERT_EQ(F.Body.size(), 2u);
  EXPECT_EQ(F.Body.front().Cond->Op, NdOp::BOOL_OR);
  EXPECT_EQ(F.Body.front().Cond->Operands[1]->Op, NdOp::BOOL_AND);
  EXPECT_EQ(F.Body.front().Body.front().Addr, 0x1400u);
  EXPECT_FALSE(recoverHighSourceRegions(F));

  for (unsigned I = 0; I < 4; ++I) {
    auto G = Example();
    auto &B = G.Body[1];
    if (I == 0)
      B.Body.front().NonEntryInstruction = 0x1500;
    if (I == 1)
      B.Body.front().RetVal = HighExpr::makeConst(2, 4);
    if (I == 2)
      B.Cond = Empty;
    if (I == 3)
      B.Body.front().CxxContinuationReturnTargets = {0x1600};
    recoverHighSourceRegions(G);
    EXPECT_EQ(G.Body.size(), 3u) << I;
  }

  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  const auto At = Source.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  compileAndRun(R"(
#include <stdint.h>
static uint32_t calls;
static uint32_t invalid_input(uint32_t n) {
  ++calls;
  return n==2;
}
)" + Source.substr(At) +
                R"(
int main(void) {
  if (check_input(0)!=7 || check_input(1)!=1 || calls) return 1;
  if (check_input(2)!=7 || calls!=1) return 2;
  return check_input(3)!=3 || calls!=2;
}
)");
}

TEST(HighSourceExpressions, FirstTripEstablishesTheLastValue) {
  const auto T = NdType::makeInt(4, false);
  auto Index = temporary(7, T, Arch::ARM);
  auto Last = temporary(8, T, Arch::ARM);
  auto Out = temporary(9, T, Arch::ARM);
  auto Word = [](uint64_t N) { return HighExpr::makeConst(N, 4); };
  auto Example = [&] {
    auto Init = assign(Index, Word(0));
    auto Empty = assign(Last, HighExpr::makeUndef(4));
    Empty.Addr = 0x1010;
    Init.IsPhiCopy = Empty.IsPhiCopy = true;
    auto Call = HighExpr::makeCall("next_element", 0x2000, {Index});
    Call->Type = T;
    auto Step = HighExpr::makeBinop(NdOp::INT_ADD, Index, Word(1));
    Step->Type = T;
    HighStmt Limit;
    Limit.Kind = StmtKind::IfElse;
    Limit.Cond = HighExpr::makeBinop(NdOp::INT_SLESS, Word(3), Index);
    Limit.Addr = 0x1020;
    Limit.Body = {assign(Out, Last)};
    Limit.ElseBody = {assign(Last, Call), assign(Index, Step)};
    Limit.ElseBody.emplace_back().Kind = StmtKind::Continue;
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Body = {Limit};
    Loop.Body.emplace_back().Kind = StmtKind::Break;
    HighFunc F;
    F.Body = {Init, Empty, Loop};
    return F;
  };
  auto F = Example();
  ASSERT_TRUE(recoverHighLoopTests(F, {}));
  ASSERT_EQ(F.Body.size(), 4u);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::Nop);
  EXPECT_EQ(F.Body[1].Addr, 0x1010u);
  auto &Loop = F.Body[2];
  ASSERT_EQ(Loop.Kind, StmtKind::DoWhile);
  EXPECT_EQ(Loop.sourceAddress(), 0x1020u);
  ASSERT_EQ(Loop.Body.size(), 2u);
  EXPECT_EQ(Loop.Body[0].Val->CallTarget, "next_element");
  EXPECT_EQ(Loop.Body[1].Val->Op, NdOp::INT_ADD);
  EXPECT_EQ(Loop.Cond->Op, NdOp::BOOL_NOT);
  EXPECT_TRUE(F.Body.back().Val->structuralEq(*Last));
  EXPECT_FALSE(recoverHighLoopTests(F, {}));

  F.Name = "last_element";
  F.Entry = 0x1000;
  F.ReturnType = T;
  F.Body.push_back(returning(Out));
  CEmitterOptions Options;
  Options.TheArch = Arch::ARM;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  const auto At = Source.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  const auto C = Source.substr(At);
  EXPECT_EQ(C.find("_known"), std::string::npos);
  EXPECT_EQ(C.find("__builtin_trap"), std::string::npos);
  compileAndRun(R"(
#include <stdint.h>
static uint32_t calls;
static uint32_t next_element(uint32_t i) {
  if (calls++ != i) __builtin_trap();
  return 16 + i;
}
)" + C + R"(
int main(void) {
  return last_element() != 19 || calls != 4;
}
)");

  for (int Variant : {0, 1, 2, 3, 4, 5, 6}) {
    auto G = Example();
    auto &Test = G.Body.back().Body[0];
    auto &Work = Test.ElseBody;
    if (Variant == 0)
      Test.Cond->Operands[0] = Word(UINT32_MAX);
    if (Variant == 1)
      G.Body[0].Val = Word(4);
    if (Variant == 2)
      Work[0].Val->Operands[0] = Last;
    if (Variant == 3)
      Work[0].Dst = Out;
    if (Variant == 4)
      Work[0].Kind = StmtKind::Continue;
    if (Variant == 5)
      Test.Cond->Operands[1] = Out;
    if (Variant == 6)
      G.Body[1].KeepsName = true;
    EXPECT_FALSE(recoverHighLoopTests(G, {})) << Variant;
    EXPECT_EQ(G.Body[1].Val->Kind, ExprKind::Undef);
  }
}

TEST(HighSourceExpressions, ClonedLiteralKeepsTheOriginalReturn) {
  const auto T = NdType::makeInt(4, false);
  auto Flag = parameter(0, T, Arch::X64);
  auto Example = [&] {
    auto Result = temporary(9, T, Arch::X64);
    HighStmt Skip;
    Skip.Kind = StmtKind::IfElse;
    Skip.Cond =
        HighExpr::makeBinop(NdOp::INT_EQUAL, Flag, HighExpr::makeConst(0, 4));
    auto Set = assign(Result, HighExpr::makeConst(7, 4));
    Set.IsPhiCopy = true;
    Set.Addr = 0x1010;
    Skip.Body = {Set};
    Skip.ElseBody = {store(parameter(1, T, Arch::X64), Flag),
                     returning(HighExpr::makeConst(7, 8))};
    auto Extend = HighExpr::makeUnary(NdOp::INT_ZEXT, Result);
    Extend->Type = NdType::makeInt(8, false);
    HighFunc F;
    F.Body = {Skip, returning(Extend)};
    F.Body.back().Addr = 0x1020;
    return F;
  };
  auto F = Example();
  ASSERT_TRUE(foldDuplicateTerminalContinuations(F));
  ASSERT_EQ(F.Body.size(), 2u);
  EXPECT_EQ(F.Body.front().Kind, StmtKind::If);
  EXPECT_EQ(F.Body.front().Cond->Op, NdOp::INT_NOTEQUAL);
  ASSERT_EQ(F.Body.front().Body.size(), 1u);
  EXPECT_EQ(F.Body.front().Body.front().Kind, StmtKind::Store);
  EXPECT_EQ(F.Body.back().Addr, 0x1020u);
  ASSERT_TRUE(F.Body.back().RetVal);
  EXPECT_EQ(F.Body.back().RetVal->ConstVal, 7u);
  // A deeper, unrelated prefix does not justify splitting the exit.
  EXPECT_FALSE(flattenHighReturnGuards(F, /*Deep=*/true));
  EXPECT_FALSE(foldDuplicateTerminalContinuations(F));

  for (int Variant : {0, 1, 2, 3, 4, 5, 6, 7}) {
    auto G = Example();
    auto &Guard = G.Body.front();
    auto &Copy = Guard.ElseBody.back();
    if (Variant == 0)
      Copy.RetVal = HighExpr::makeConst(8, 8);
    if (Variant == 1)
      Guard.Body.front().KeepsName = true;
    if (Variant == 2)
      G.Body.back().RetVal->Operands[0] = Flag;
    if (Variant == 3)
      Guard.Body.front().Val = HighExpr::makeCall("read", 0x2000, {});
    if (Variant == 4)
      Copy.Addr = 0x1040;
    if (Variant == 5) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = 0x1020;
      G.Body.insert(G.Body.begin(), Jump);
    }
    if (Variant == 6)
      Copy.RetVal->ConstProvenance = ConstantAddressProvenance::DataAddress;
    if (Variant == 7)
      G.Body.back().RetVal->Op = NdOp::INT_SEXT;
    EXPECT_FALSE(foldDuplicateTerminalContinuations(G)) << Variant;
  }
}

TEST(HighSourceExpressions, TheEarlyReleaseReturnsOnItsOwnEdge) {
  const auto T = NdType::makeInt(8, false);
  auto Source = parameter(0, T, Arch::X64);
  auto Result = parameter(1, T, Arch::X64);
  auto Local = [&](int N) { return temporary(N, T, Arch::X64); };
  auto P = Local(1);
  auto R = Local(2);
  auto Release = [&](ExprPtr Ptr, unsigned I) {
    auto Call = HighExpr::makeCall("release", 0x2000, {Ptr});
    Call->Type = T;
    Call->CallSiteAddr = 0x1100 + I;
    auto S = assign(Local(I), Call);
    S.Addr = Call->CallSiteAddr;
    return S;
  };
  auto Example = [&] {
    HighStmt Success;
    Success.Kind = StmtKind::IfElse;
    Success.Cond = Result;
    Success.Body = {Release(Source, 3), assign(P, parameter(2, T, Arch::X64)),
                    assign(R, parameter(3, T, Arch::X64))};
    Success.ElseBody = {assign(P, Source), assign(R, Result)};
    for (auto &S : Success.ElseBody)
      S.IsPhiCopy = true;
    HighFunc F;
    F.Body = {Success, Release(P, 4), returning(R)};
    F.Body.back().Addr = 0x1120;
    return F;
  };
  auto F = Example();
  ASSERT_TRUE(foldDuplicateTerminalContinuations(F));
  ASSERT_EQ(F.Body.front().ElseBody.size(), 4u);
  const auto &Arm = F.Body.front().ElseBody;
  EXPECT_EQ(Arm[2].Val->CallSiteAddr, 0x1104u);
  EXPECT_EQ(Arm[2].Addr, 0u);
  EXPECT_EQ(Arm[2].sourceAddress(), 0x1104u);
  EXPECT_EQ(Arm.back().Kind, StmtKind::Return);
  EXPECT_EQ(Arm.back().Addr, 0u);
  EXPECT_EQ(Arm.back().sourceAddress(), 0x1120u);
  EXPECT_EQ(F.Body.back().Addr, 0x1120u);
  EXPECT_FALSE(foldDuplicateTerminalContinuations(F));

  F.Entry = 0x1000;
  F.Name = "complete";
  F.Params = {{"arg0", T}, {"arg1", T}, {"arg2", T}, {"arg3", T}};
  F.ReturnType = T;
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  std::string SourceText;
  llvm::raw_string_ostream OS(SourceText);
  ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  const auto At = SourceText.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  compileAndRun(R"(
#include <stdint.h>
static unsigned log_value;
static uint64_t release(uint64_t p) {
  log_value = 10 * log_value + p;
  return 0;
}
)" + SourceText.substr(At) +
                R"(
int main(void) {
  if (complete(3, 0, 4, 5) || log_value != 3) return 1;
  log_value = 0;
  return complete(3, 1, 4, 5) != 5 || log_value != 34;
}
)");

  for (int Variant : {0, 1, 2, 3, 4}) {
    auto G = Example();
    if (Variant == 0)
      G.Body[1].Val->CallTarget = "different";
    if (Variant == 1)
      G.Body.front().ElseBody[0].Val = Local(7);
    if (Variant == 2)
      G.Body[1].Val->DoesNotReturn = true;
    if (Variant == 3)
      G.Body.front().ElseBody[1].IsPhiCopy = false;
    if (Variant == 4)
      G.Body[1].Val->IntrinsicOutputs.push_back(P->Var);
    EXPECT_FALSE(foldDuplicateTerminalContinuations(G)) << Variant;
  }
}

TEST(HighSourceExpressions, AGuardedActionSharesItsLiteralExit) {
  const auto T = NdType::makeInt(4, false);
  auto Flag = parameter(0, T, Arch::X64);
  auto Out = parameter(1, T, Arch::X64);
  HighStmt Branch;
  Branch.Kind = StmtKind::Goto;
  Branch.GotoTarget = 0x1060;
  HighStmt Test;
  Test.Kind = StmtKind::If;
  Test.Cond = Flag;
  Test.Body = {Branch};
  HighStmt Work;
  Work.Kind = StmtKind::If;
  Work.Addr = 0x1060;
  Work.Cond = parameter(2, T, Arch::X64);
  Work.Body = {store(Out, Flag)};
  HighFunc F;
  F.Body = {Test, returning(HighExpr::makeConst(3, 4)), Work,
            returning(HighExpr::makeConst(7, 4))};
  F.Body.back().Addr = 0x1070;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  ASSERT_EQ(F.Body.size(), 3u);
  ASSERT_EQ(F.Body[1].Kind, StmtKind::If);
  ASSERT_EQ(F.Body[1].Body.size(), 1u);
  EXPECT_EQ(F.Body[1].Body.front().Kind, StmtKind::Store);
  ASSERT_EQ(F.Body[2].Kind, StmtKind::Return);
  ASSERT_TRUE(F.Body[2].RetVal);
  EXPECT_EQ(F.Body[2].sourceAddress(), 0x1070u);
  EXPECT_EQ(F.Body[2].RetVal->ConstVal, 7u);
}

TEST(HighSourceExpressions, ExclusiveFinalizersReturnTheirOwnCall) {
  const auto T = NdType::makeInt(8, false);
  auto In = [&](int N) { return parameter(N, T, Arch::X64); };
  auto Local = [&](int N) { return temporary(N, T, Arch::X64); };
  auto Finish = [&](int N) {
    auto Call = HighExpr::makeCall("finish", 0x2000, {In(0)});
    Call->Type = T;
    Call->CallSiteAddr = 0x1100 + N;
    auto S = assign(Local(N), Call);
    S.Addr = Call->CallSiteAddr;
    return S;
  };
  auto Act = [&](int N) {
    auto Call = HighExpr::makeCall("note", 0x3000, {HighExpr::makeConst(N, 8)});
    Call->Type = T;
    Call->CallSiteAddr = 0x1200 + N;
    auto S = assign(Local(10 + N), Call);
    S.Addr = Call->CallSiteAddr;
    return S;
  };
  auto Guard = [&](int N) {
    HighStmt S;
    S.Kind = StmtKind::If;
    S.Cond = In(N);
    return S;
  };
  auto Example = [&] {
    auto Cheap = Guard(3);
    Cheap.Body = {Act(4), Finish(2), returning(Local(2))};
    for (auto &S : Cheap.Body)
      S.Addr = 0;
    auto Short = Guard(2);
    Short.Body = {Act(2), Finish(1), returning(Local(1))};
    auto Handle = Guard(1);
    Handle.Body = {Short, Cheap, Act(3), Act(4)};
    auto Work = Guard(4);
    Work.Body = {Handle, Finish(2), returning(Local(2))};
    HighFunc F;
    F.Body = {Work, Act(1), Finish(3), returning(Local(3))};
    F.Body.back().Addr = 0x1150;
    return F;
  };
  auto F = Example();
  ASSERT_TRUE(foldDuplicateTerminalContinuations(F));
  ASSERT_EQ(F.Body.size(), 3u);
  const auto &Top = F.Body.front();
  ASSERT_EQ(Top.Kind, StmtKind::IfElse);
  ASSERT_EQ(Top.ElseBody.size(), 1u);
  ASSERT_EQ(Top.Body.size(), 1u);
  const auto &Check = Top.Body.front().Body;
  ASSERT_EQ(Check.size(), 1u);
  ASSERT_EQ(Check.front().Kind, StmtKind::IfElse);
  ASSERT_EQ(Check.front().ElseBody.size(), 2u);
  EXPECT_EQ(Check.front().ElseBody.back().Addr, 0x1204u);
  EXPECT_EQ(F.Body[1].Val->CallSiteAddr, 0u);
  EXPECT_EQ(F.Body.back().Addr, 0x1150u);
  EXPECT_FALSE(foldDuplicateTerminalContinuations(F));
  F.Entry = 0x1000;
  F.Name = "work";
  F.Params = {{"arg0", T}, {"arg1", T}, {"arg2", T}, {"arg3", T}, {"arg4", T}};
  F.ReturnType = T;
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  const auto At = Text.find("/* neverd.entry:");
  ASSERT_NE(At, std::string::npos);
  compileAndRun(R"(
#include <stdint.h>
static unsigned events;
static uint64_t note(uint64_t x) { events = events*10+x; return x; }
static uint64_t finish(uint64_t x) { note(5); return events+x; }
)" + Text.substr(At) +
                R"(
int main(void) {
  for (unsigned k=0;k<16;k++) {
    unsigned a=k&1, b=k&2, c=k&4, d=k&8;
    unsigned want=!d ? 15 : !a ? 5 : b ? 25 : c ? 45 : 345;
    events=0;
    if (work(7,a,b,c,d)!=want+7 || events!=want) return 1;
  }
  return 0;
}
)");
  // The result can pass through a wide destination and a low-word view.
  // An extraction at a different offset must not become that low word.
  for (bool Same : {true, false}) {
    const auto Word = NdType::makeInt(4, false);
    auto Part = [&](ExprPtr Value, uint64_t Offset) {
      auto V = HighExpr::makeBinop(NdOp::SUBBYTES, Value,
                                   HighExpr::makeConst(Offset, 4));
      V->Type = Word;
      return V;
    };
    auto Wide = [&](int N) {
      auto S = Finish(N);
      S.Val = HighExpr::makeUnary(NdOp::INT_ZEXT, Part(S.Val, 0));
      S.Val->Type = T;
      return S;
    };
    auto Test = Guard(1);
    Test.Body = {Act(2), Wide(1), returning(Part(Local(1), Same ? 0 : 4))};
    HighFunc G;
    G.Body = {Test, Act(3), Wide(2), returning(Part(Local(2), 0))};
    EXPECT_EQ(foldDuplicateTerminalContinuations(G), Same);
    if (Same) {
      ASSERT_EQ(G.Body.size(), 3u);
      EXPECT_EQ(G.Body[1].Val->Op, NdOp::INT_ZEXT);
      EXPECT_EQ(G.Body.back().RetVal->Op, NdOp::SUBBYTES);
      EXPECT_EQ(G.Body[1].Val->Operands[0]->Operands[0]->CallSiteAddr, 0u);
    }
  }
  for (int N : {0, 1, 2, 3, 4, 5}) {
    auto G = Example();
    G.Body.front().Body = {Act(2), Finish(2), returning(Local(2))};
    auto &Last = G.Body[2];
    if (N == 0)
      Last.Val->Operands[0] = In(1);
    if (N == 1)
      G.Body.back().RetVal = In(0);
    if (N == 2)
      Last.Val->IntrinsicOutputs.push_back(Local(6)->Var);
    if (N == 3)
      Last.KeepsName = true;
    if (N == 4)
      Last.Val->DoesNotReturn = true;
    if (N == 5) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = G.Body[1].Addr;
      G.Body.insert(G.Body.begin(), Jump);
    }
    EXPECT_FALSE(foldDuplicateTerminalContinuations(G)) << N;
  }
}

TEST(HighSourceExpressions, SeparateVoidReturnsKeepTheirInstructionSites) {
  const auto T = NdType::makeInt(8);
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Cond = parameter(0, T, Arch::X64);
  Guard.Body = {returning(nullptr)};
  Guard.Body.front().Addr = 0x1010;
  HighFunc F;
  F.Body = {Guard,
            store(HighExpr::makeConst(0x3000, 8), HighExpr::makeConst(0, 8)),
            returning(nullptr)};
  F.Body.back().Addr = 0x1020;
  EXPECT_FALSE(foldDuplicateTerminalContinuations(F));
  ASSERT_EQ(F.Body.size(), 3u);
  EXPECT_EQ(F.Body.front().Body.front().Addr, 0x1010u);
  auto Branching = F;
  Guard.Body = {F.Body[1]};
  Branching.Body[1] = Guard;
  EXPECT_TRUE(foldDuplicateTerminalContinuations(Branching));
  // A copied exit is a real duplicate and can still be factored.
  F.Body.front().Body.front().Addr = F.Body.back().Addr;
  EXPECT_TRUE(foldDuplicateTerminalContinuations(F));
  EXPECT_EQ(F.Body.size(), 2u);
}

TEST(HighSourceExpressions, CommonTerminalCallUsesTheValueActuallyPublished) {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  const auto P = NdType::makePtr(T);
  auto Example = [&] {
    HighFunc F;
    F.ReturnType = T;
    F.Params = {{"arg0", P}, {"arg1", T}};
    auto Slot = parameter(0, P, A);
    auto Old = temporary(11, T, A);
    auto Fresh = temporary(12, T, A);
    Fresh->Var.Kind = MedVar::Reg;
    auto Finish = [&](unsigned Id, ExprPtr Word) {
      auto Value = temporary(Id, T, A);
      Value->Var.Kind = MedVar::Reg;
      auto Call =
          HighExpr::makeCall("consume", 0x3000, {parameter(1, T, A), Word});
      Call->CallSiteAddr = 0x1000 + Id;
      Call->Type = T;
      return std::vector<HighStmt>{assign(Value, Call), returning(Value)};
    };
    HighStmt Guard;
    Guard.Kind = StmtKind::If;
    Guard.Cond =
        HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Old, HighExpr::makeConst(0, 8));
    Guard.Body = Finish(20, Old);
    auto Create = HighExpr::makeCall("create_word", 0x2000, {});
    Create->Type = NdType::makeInt(8, true);
    Create->CallSiteAddr = 0x1010;
    F.Body = {assign(Old, HighExpr::makeLoad(Slot, T)), Guard,
              assign(Fresh, Create), store(Slot, Fresh)};
    auto Miss = Finish(30, Fresh);
    F.Body.insert(F.Body.end(), Miss.begin(), Miss.end());
    return F;
  };
  std::string Source;
  for (bool Fold : {false, true}) {
    auto F = Example();
    F.Name = Fold ? "after_publish" : "before_publish";
    if (Fold) {
      ASSERT_TRUE(foldDuplicateTerminalContinuations(F));
      ASSERT_EQ(F.Body.size(), 4u);
      EXPECT_EQ(F.Body[2].Val->CallSiteAddr, 0u);
      EXPECT_EQ(F.Body[1].Body.front().Val->CallSiteAddr, 0x1010u);
      EXPECT_FALSE(foldDuplicateTerminalContinuations(F));
    }
    CEmitterOptions Options;
    Options.TheArch = A;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  }
  Source += R"(
static uint64_t next;
static unsigned creates, consumes;
int64_t create_word(void) { ++creates; return (int64_t)next; }
int64_t consume(uint64_t a, uint64_t b) { ++consumes; return (int64_t)(a ^ b); }
int main(void) {
  for (unsigned initial=0;initial<3;++initial)
    for (next=0;next<3;++next) {
      uint64_t word=initial;
      creates=consumes=0;
      uint64_t expected=before_publish(&word, 9);
      if (consumes!=1 || creates!=(!initial)) return 1;
      word=initial; creates=consumes=0;
      if (after_publish(&word, 9)!=expected ||
          word!=(initial ? initial : next) || creates!=(!initial) || consumes!=1)
        return 2;
    }
  return 0;
}
)";
  compileAndRun(Source);
  for (unsigned Variant = 0; Variant != 6; ++Variant) {
    auto F = Example();
    switch (Variant) {
    case 0:
      F.Body[3].StoreAddr = HighExpr::makeConst(0x4000, 8);
      break;
    case 1:
      F.Body[4].Val->Operands[0] = HighExpr::makeConst(1, 8);
      break;
    case 2:
      F.Body[4].Val->CallAddr = 0x4000;
      break;
    case 3:
      F.Body[3].ObservedStore = true;
      break;
    case 4:
      F.Body[2].Val->Operands.push_back(F.Body.front().Dst);
      break;
    case 5:
      F.Body[2].Val->Operands.push_back(F.Body[2].Dst);
      break;
    }
    EXPECT_FALSE(foldDuplicateTerminalContinuations(F)) << Variant;
  }
}

HighFunc duplicatedContinuation() {
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  const auto P = NdType::makePtr(T);
  HighFunc F;
  F.Name = "shared_continuation";
  F.ReturnType = T;
  F.Params = {{"arg0", P}, {"arg1", T}};
  auto Tail = [&](unsigned Id) {
    auto Word = temporary(Id, T, A);
    auto Result = temporary(Id + 1, T, A);
    auto Finish = HighExpr::makeCall("finish", 0x3000, {Word});
    Finish->Type = T;
    Finish->CallSiteAddr = Id;
    HighStmt Guard;
    Guard.Kind = StmtKind::If;
    Guard.Cond = Word;
    Guard.Body = {assign(Result, Finish), returning(Result)};
    return std::vector<HighStmt>{
        assign(Word, HighExpr::makeLoad(parameter(0, P, A), T)), Guard,
        returning(HighExpr::makeConst(0, 8))};
  };
  HighStmt Branch;
  Branch.Kind = StmtKind::If;
  Branch.Addr = 0x1000;
  Branch.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, parameter(1, T, A),
                                    HighExpr::makeConst(1, 8));
  Branch.Body = Tail(20);
  auto Prepared = temporary(10, T, A);
  auto Prepare = HighExpr::makeCall("prepare", 0x2000, {parameter(0, P, A)});
  Prepare->Type = T;
  Prepare->CallSiteAddr = 0x1004;
  HighStmt Failed;
  Failed.Kind = StmtKind::If;
  Failed.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Prepared);
  Failed.Body = {returning(HighExpr::makeConst(0, 8))};
  F.Body = {Branch, assign(Prepared, Prepare), Failed};
  auto Last = Tail(30);
  F.Body.insert(F.Body.end(), Last.begin(), Last.end());
  return F;
}

TEST(HighSourceExpressions, CommonTerminalTailReadsAfterTheOptionalCall) {
  auto F = duplicatedContinuation();
  std::string Source;
  for (bool Folded : {false, true}) {
    F.Name = Folded ? "after_tail" : "before_tail";
    if (Folded) {
      ASSERT_TRUE(foldDuplicateTerminalContinuations(F));
      ASSERT_EQ(F.Body.size(), 4u);
      ASSERT_EQ(F.Body.front().Body.size(), 2u);
      const auto &Prepare = F.Body.front().Body.front().Val;
      ASSERT_EQ(Prepare->Kind, ExprKind::Call);
      EXPECT_EQ(Prepare->CallSiteAddr, 0x1004u);
      EXPECT_FALSE(foldDuplicateTerminalContinuations(F));
    }
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  }
  Source += R"(
static unsigned prepares, finishes, gate;
static uint64_t replacement;
int64_t prepare(uintptr_t address) {
  ++prepares; *(uint64_t *)address=replacement; return gate;
}
int64_t finish(uint64_t word) { ++finishes; return (int64_t)(word+3); }
int main(void) {
  uint64_t seeds[]={0,1,UINT64_MAX,UINT64_C(0x100000000)};
  for (unsigned reason=0;reason<4;++reason)
    for (gate=0;gate<2;++gate)
      for (unsigned i=0;i<4;++i)
        for (unsigned j=0;j<4;++j) {
          uint64_t word=seeds[i]; replacement=seeds[j];
          prepares=finishes=0;
          uint64_t expected=before_tail(&word,reason);
          unsigned p=prepares, f=finishes;
          word=seeds[i]; prepares=finishes=0;
          if (after_tail(&word,reason)!=expected || prepares!=p || finishes!=f)
            return 1;
          if (prepares!=(reason==1) || word!=(reason==1?replacement:seeds[i]))
            return 2;
        }
  return 0;
}
)";
  compileAndRun(Source);
}

TEST(HighSourceExpressions, CommonTerminalTailRequiresExactEffectsAndNames) {
  for (unsigned Variant = 0; Variant != 8; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = duplicatedContinuation();
    auto &Arm = F.Body.front().Body;
    if (Variant == 0)
      Arm[0].Val->MemoryOrdering = NdMemoryOrdering::Acquire;
    else if (Variant == 1)
      Arm[1].Body[0].Val->CallAddr = 0x4000;
    else if (Variant == 2)
      Arm[1].Body[0].Val->Operands[0] = HighExpr::makeConst(7, 8);
    else if (Variant == 3)
      F.Body.insert(F.Body.begin(),
                    store(HighExpr::makeConst(0x9000, 8), Arm[0].Dst));
    else if (Variant == 4) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = Arm[0].Addr = 0x1040;
      F.Body.insert(F.Body.begin(), Jump);
    } else if (Variant == 5)
      Arm[1].Body[0].Val->Kind = ExprKind::Undef;
    else if (Variant == 6) {
      Arm[0].Dst->Var.Kind = MedVar::Reg;
    } else {
      HighStmt Try;
      Try.Kind = StmtKind::SEHTry;
      Try.Body = std::move(Arm);
      Arm = {Try};
    }
    foldDuplicateTerminalContinuations(F);
    // A separate common `return 0` may still fold. This differing outer
    // continuation must retain its original condition and arm.
    bool Preserved = false;
    walkStmts(F.Body, [&](const HighStmt &S) {
      if (S.Addr == 0x1000 && S.Cond)
        Preserved = S.Cond->Op == NdOp::INT_NOTEQUAL;
    });
    EXPECT_TRUE(Preserved);
  }
}

TEST(HighSourceExpressions, CommonTerminalTailMatchesRuntimeIndirectTargets) {
  for (bool DifferentTarget : {false, true}) {
    auto F = duplicatedContinuation();
    const auto T = NdType::makeInt(8, false);
    F.Params.push_back({"arg2", T});
    const auto A = F.Body.front().Body[1].Body[0].Val;
    const auto B = F.Body[F.Body.size() - 2].Body[0].Val;
    for (const auto &Call : {A, B}) {
      Call->CallTarget = "indirect";
      Call->IsIndirectCall = true;
      Call->CallAddr = Call->CallSiteAddr;
      Call->IndirectTarget = parameter(2, T, Arch::X64);
    }
    if (DifferentTarget)
      B->IndirectTarget = parameter(1, T, Arch::X64);
    foldDuplicateTerminalContinuations(F);
    EXPECT_EQ(F.Body.front().Cond->Op,
              DifferentTarget ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL);
  }
}

TEST(HighSourceExpressions, CommonTerminalTailKeepsExceptionEntries) {
  // The unwinder enters a catch continuation, landing pad or dispatcher entry
  // without a goto. Folding the arm that holds one would delete that entry.
  constexpr va_t Entry = 0x1040;
  for (unsigned Variant = 0; Variant != 3; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = duplicatedContinuation();
    F.Body.front().Body.front().Addr = Entry;
    MedFunc Med;
    if (Variant == 0) {
      HighEHClause Catch;
      Catch.Kind = HighEHClauseKind::CxxCatch;
      Catch.HandlerVA = 0x5000;
      Catch.ContinuationVAs = {Entry};
      HighStmt Try;
      Try.Kind = StmtKind::CxxTry;
      Try.EHIsReducible = false;
      Try.EHClauses = {Catch};
      Try.EHClauseBodies = {{}};
      F.Body.insert(F.Body.begin(), Try);
    } else if (Variant == 1) {
      F.ExceptionMetadata = ExceptionFunction{};
      F.ExceptionMetadata->PersonalityVA = 0x9000;
    } else {
      MedBlock Pad;
      Pad.StartAddr = Entry;
      Pad.ExceptionalPreds.emplace_back();
      Med.Blocks.push_back(std::move(Pad));
    }
    EXPECT_FALSE(foldDuplicateTerminalContinuations(F, &Med));
    bool Kept = false;
    walkStmts(F.Body, [&](const HighStmt &S) { Kept |= S.Addr == Entry; });
    EXPECT_TRUE(Kept);
  }
  auto Plain = duplicatedContinuation();
  MedFunc Med;
  EXPECT_TRUE(foldDuplicateTerminalContinuations(Plain, &Med));
}

TEST(HighSourceExpressions, TypedIndirectCallUsesTheCapturedRuntimeTarget) {
  class CalleeTypes : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x2000)
        return std::nullopt;
      FunctionSym F;
      F.Name = "signature_only";
      F.Addr = Address;
      F.ReturnType = NdType::makeInt(4, true);
      F.Params = {{"value", NdType::makeInt(8, false)}};
      return F;
    }
  } Debug;
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  const auto Result = NdType::makeInt(4, true);
  HighFunc F;
  F.Name = "captured_callback";
  F.ReturnType = Result;
  F.Params = {{"arg0", T}, {"arg1", T}};
  auto Captured = temporary(20, T, A);
  auto Call = HighExpr::makeCall("indirect", 0x2000, {parameter(1, T, A)});
  Call->Type = Result;
  Call->IsIndirectCall = true;
  Call->IndirectTarget = integerView(Captured, NdType::makeInt(8, true));
  F.Body = {assign(Captured, parameter(0, T, A)),
            assign(parameter(0, T, A), HighExpr::makeConst(0, 8)),
            returning(Call)};
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = A;
  Options.Format = BinaryFormat::COFF;
  ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options, &Debug));
  EXPECT_NE(Source.find("int32_t (*t20)(uint64_t)"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("t20(arg1)"), std::string::npos) << Source;
  Source += R"(
static int32_t actual(uint64_t x) { return (int32_t)x+7; }
int32_t signature_only(uint64_t x) { return -99; }
int main(void) {
  return captured_callback((uint64_t)(uintptr_t)&actual,5)!=12;
}
)";
  compileAndRun(Source);
}
TEST(HighSourceExpressions, CallbackPrototypeDeclaresAnOpaqueEnumPointer) {
  // A pointer needs the enumeration's declaration, not its enumerators or
  // underlying layout. The target still comes from the captured value.
  class CalleeTypes : public NullDebugContext {
  public:
    bool hasInfo() const override { return true; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x2000)
        return std::nullopt;
      FunctionSym F;
      F.Name = "signature_only";
      F.Addr = Address;
      F.ReturnType = NdType::makeInt(4, true);
      F.Params = {{"value", NdType::makePtr(NdType::makeNamedRecord(
                                "STATE", 4, /*Enum=*/true))}};
      return F;
    }
  } Debug;
  const auto A = Arch::X64;
  const auto T = NdType::makeInt(8, false);
  const auto Result = NdType::makeInt(4, true);
  HighFunc F;
  F.Name = "captured_callback";
  F.ReturnType = Result;
  F.Params = {{"arg0", T}, {"arg1", T}};
  auto Captured = temporary(20, T, A);
  auto Call = HighExpr::makeCall("indirect", 0x2000, {parameter(1, T, A)});
  Call->Type = Result;
  Call->IsIndirectCall = true;
  Call->IndirectTarget = integerView(Captured, NdType::makeInt(8, true));
  F.Body = {assign(Captured, parameter(0, T, A)),
            assign(parameter(0, T, A), HighExpr::makeConst(0, 8)),
            returning(Call)};
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = A;
  Options.Format = BinaryFormat::COFF;
  bool Emitted = false;
  ASSERT_NO_THROW(Emitted = HighCEmitter().emit({F}, Out, Options, &Debug));
  ASSERT_TRUE(Emitted);
  EXPECT_NE(Source.find("typedef enum STATE STATE;"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("int32_t (*t20)(STATE*)"), std::string::npos) << Source;
  Source += R"(
static int token;
static int32_t actual(STATE *value) { return value == (STATE *)(void *)&token; }
int main(void) {
  return captured_callback((uint64_t)(uintptr_t)&actual,
                           (uint64_t)(uintptr_t)&token) != 1;
}
)";
  compileAndRun(Source);
}
TEST(HighSourceExpressions, PredicateCleanupKeepsDistinctIndirectCallEffects) {
  const auto T = NdType::makeInt(8, false);
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    SCOPED_TRACE(Variant);
    HighFunc F;
    F.Entry = 0x1000;
    F.Name = "kept_predicate_calls";
    F.ReturnType = T;
    F.Params = {{"arg0", T}, {"arg1", T}, {"arg2", T}};
    auto First =
        HighExpr::makeCall("indirect", 0x2000, {parameter(0, T, Arch::X64)});
    First->Type = T;
    First->CallSiteAddr = 0x1000;
    First->IsIndirectCall = true;
    First->IndirectTarget = parameter(1, T, Arch::X64);
    auto Next = std::make_shared<HighExpr>(*First);
    Next->CallSiteAddr = 0x1010;
    Next->CallAddr = Variant == 0 ? 0x3000 : First->CallAddr;
    Next->IndirectTarget = parameter(2, T, Arch::X64);
    Next->Operands = {HighExpr::makeBinop(
        NdOp::INT_ADD, parameter(0, T, Arch::X64), HighExpr::makeConst(1, 8))};
    if (Variant == 2)
      Next->CallSiteAddr = First->CallSiteAddr = 0;
    if (Variant == 3)
      Next->CallSiteAddr = First->CallSiteAddr;
    HighStmt Inner;
    Inner.Kind = StmtKind::If;
    Inner.Addr = 0x1020;
    Inner.Cond = parameter(0, T, Arch::X64);
    Inner.Body = {returning(parameter(0, T, Arch::X64))};
    HighStmt Outer;
    Outer.Kind = StmtKind::If;
    Outer.Addr = F.Entry;
    Outer.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, First,
                                     HighExpr::makeConst(UINT64_MAX, 8));
    auto Effect = assign(temporary(20, T, Arch::X64), Next);
    Effect.Addr = 0x1010;
    Outer.Body = {Effect, Inner, returning(HighExpr::makeConst(0, 8))};
    F.Body = {Outer, returning(HighExpr::makeConst(0, 8))};
    MedFunc Med;
    Med.CC = CallingConv::Win64;
    structureIfElse(F, 10, &Med);
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
    Text += R"(
static unsigned predicates, normal_calls, shared_calls;
static uint64_t selected, observed;
static uint64_t predicate(uint64_t value) { ++predicates; return selected; }
static uint64_t normal(uint64_t value) { ++normal_calls; observed=value; return 7; }
static uint64_t shared(uint64_t value) { ++shared_calls; observed=value; return selected; }
int main(void) {
  uint64_t choices[]={0,1,UINT64_MAX,UINT64_C(0x8000000000000000)};
  for (unsigned i=0;i!=4;++i) for (unsigned value=0;value!=2;++value) {
    selected=choices[i]; predicates=normal_calls=0; observed=0;
    uint64_t result=kept_predicate_calls(value,(uintptr_t)&predicate,
                                       (uintptr_t)&normal);
    unsigned taken=selected!=UINT64_MAX;
    if (result!=(taken?value:0) || predicates!=1 || normal_calls!=taken ||
        observed!=(taken?value+1:0)) return 1;
    shared_calls=0; observed=0;
    result=kept_predicate_calls(value,(uintptr_t)&shared,(uintptr_t)&shared);
    if (result!=(taken?value:0) || shared_calls!=1+taken ||
        observed!=(taken?value+1:value)) return 2;
  }
  return 0;
}
)";
    compileAndRun(Text);
  }
}

TEST(HighSourceExpressions, ComposedPredicateCallRunsOnce) {
  // if (arg1) { t1 = arg0 + 1; t2 = call(t1); if (t2 == 0) return 1; }
  // Composing the prefix spells the condition's call with arg0 + 1. The
  // original assignment is the same execution and must not remain as well.
  const auto T = NdType::makeInt(8, false);
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "composed_predicate_call";
  F.ReturnType = T;
  F.Params = {{"arg0", T}, {"arg1", T}, {"arg2", T}};
  auto Plus = temporary(10, T, Arch::X64);
  auto Result = temporary(20, T, Arch::X64);
  auto Call = HighExpr::makeCall("indirect", 0x2000, {Plus});
  Call->Type = T;
  Call->CallSiteAddr = 0x1010;
  Call->IsIndirectCall = true;
  Call->IndirectTarget = parameter(2, T, Arch::X64);
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x1020;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, Result, HighExpr::makeConst(0, 8));
  Inner.Body = {returning(HighExpr::makeConst(1, 8))};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = F.Entry;
  Outer.Cond =
      HighExpr::makeBinop(NdOp::INT_NOTEQUAL, parameter(1, T, Arch::X64),
                          HighExpr::makeConst(0, 8));
  auto Add = assign(Plus, HighExpr::makeBinop(NdOp::INT_ADD,
                                              parameter(0, T, Arch::X64),
                                              HighExpr::makeConst(1, 8)));
  Add.Addr = 0x1008;
  auto Effect = assign(Result, Call);
  Effect.Addr = 0x1010;
  Outer.Body = {Add, Effect, Inner};
  F.Body = {Outer, returning(HighExpr::makeConst(0, 8))};
  MedFunc Med;
  Med.CC = CallingConv::Win64;
  structureIfElse(F, 10, &Med);
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  const std::string Emitted = Text;
  Text += R"(
static unsigned calls;
static uint64_t probe(uint64_t value) { ++calls; return value == 5 ? 0 : 1; }
int main(void) {
  for (uint64_t value = 3; value != 7; ++value)
    for (uint64_t guard = 0; guard != 2; ++guard) {
      calls = 0;
      uint64_t result = composed_predicate_call(value, guard,
                                                (uintptr_t)&probe);
      if (result != (guard && value + 1 == 5) || calls != guard)
        return 1;
    }
  return 0;
}
)";
  SCOPED_TRACE(Emitted);
  compileAndRun(Text);
}

TEST(HighSourceExpressions, GuardAndCallShareTheComputedTarget) {
  MedFunc Med;
  Med.Entry = 0x1000;
  Med.Name = "shared_target";
  Med.CC = CallingConv::Win64;
  Med.ReturnType = NdType::makeInt(8, false);
  auto P0 = parameter(0, NdType::makeInt(8, false), Arch::X64)->Var;
  auto P1 = parameter(1, NdType::makeInt(4, false), Arch::X64)->Var;
  Med.Params = {P0, P1};
  const auto Value = [](int Id, unsigned Bytes) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.SSAVer = 1;
    V.Size = Bytes;
    V.TheArch = Arch::X64;
    return V;
  };
  const auto Op = [](NdOp Code, MedVar Output,
                     std::initializer_list<MedVar> Inputs) {
    MedOp O;
    O.Opcode = Code;
    O.Output = Output;
    for (const auto &V : Inputs)
      O.addInput(V);
    return O;
  };
  const auto Return = [&](MedVar Result, int Block) {
    auto RAX = Value(20 + Block, 8);
    RAX.Kind = MedVar::Reg;
    RAX.RegOff = x86reg::RAX;
    return std::vector<MedOp>{Op(NdOp::COPY, RAX, {Result}),
                              Op(NdOp::RETURN, {}, {RAX})};
  };
  MedBlock Entry, Call, Empty;
  Entry.Id = 0;
  Entry.StartAddr = 0x1000;
  Entry.Succs = {2, 1};
  Entry.Ops = {
      Op(NdOp::INT_XOR, Value(2, 4), {P1, MedVar::makeConst(0x55, 4)}),
      Op(NdOp::INT_ZEXT, Value(3, 8), {Value(2, 4)}),
      Op(NdOp::INT_ADD, Value(4, 8), {P0, Value(3, 8)}),
      Op(NdOp::INT_EQUAL, Value(5, 1), {Value(4, 8), MedVar::makeConst(0, 8)}),
      Op(NdOp::COND_BR, {}, {MedVar::makeConst(0x1020, 8), Value(5, 1)})};
  Call.Id = 1;
  Call.StartAddr = 0x1010;
  Call.Preds = {0};
  Call.Ops = {Op(NdOp::INDIR_CALL, Value(6, 8), {Value(4, 8), Value(4, 8)})};
  Call.Ops[0].ExactArguments = true;
  Call.Ops[0].CallSiteId = 1;
  Call.Ops[0].CalleeRegisterArgs = 1;
  auto Tail = Return(Value(6, 8), 1);
  Call.Ops.insert(Call.Ops.end(), Tail.begin(), Tail.end());
  Empty.Id = 2;
  Empty.StartAddr = 0x1020;
  Empty.Preds = {0};
  Empty.Ops = Return(MedVar::makeConst(0, 8), 2);
  Med.Blocks = {Entry, Call, Empty};
  for (auto &B : Med.Blocks) {
    B.EndAddr = B.StartAddr + B.Ops.size();
    for (size_t I = 0; I < B.Ops.size(); ++I)
      B.Ops[I].Addr = B.StartAddr + I;
  }
  MedCallInfo Info;
  Info.BlockId = 1;
  Info.OpIdx = 0;
  Info.IsIndirect = true;
  Info.Args = {Value(4, 8)};
  Med.CallInfos.push_back(Info);
  auto F = MedToHighConverter().convert(Med, Arch::X64);
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  const auto Xor = Text.find("0x55");
  ASSERT_NE(Xor, std::string::npos) << Text;
  EXPECT_EQ(Text.find("0x55", Xor + 1), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__builtin_bit_cast"), std::string::npos) << Text;
  Text += R"(
static uint64_t actual(uint64_t target) { return target^0x123; }
int main(void) {
  uint32_t words[]={0,0x55,UINT32_MAX,UINT32_C(0x80000000)};
  uint64_t address=(uint64_t)(uintptr_t)&actual;
  for (unsigned i=0;i<4;++i) {
    uint64_t offset=(uint64_t)(words[i]^0x55u);
    if (shared_target(address-offset,words[i])!=(address^0x123)) return 1;
    if (shared_target(0-offset,words[i])) return 2;
  }
  return 0;
}
)";
  compileAndRun(Text);
}

} // namespace
