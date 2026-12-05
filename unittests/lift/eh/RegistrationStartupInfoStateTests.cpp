//===- RegistrationStartupInfoStateTests.cpp - PE32 runtime output bounds -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reject partial overlaps between a startup output and frame administration.

#include "../../../lib/ir/low/X86/RegistrationStateSolver.h"
#include "RegistrationFilterTestUtils.h"
#include "RegistrationStateTestUtils.h"
#include "gtest/gtest.h"

#include "neverd/lift/X86/X86Regs.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::registration_state;
using namespace neverd::registration_test;

namespace {
LowFunc makeStartupFrame(unsigned Protocol, int32_t Output = -108) {
  auto F = makeJumpFrame(0);
  if (Protocol)
    initializeEH4JumpFrame(F, Protocol == 2);
  auto &Setup = F.Blocks[1];
  emitOp(Setup, 0x1086, NdOp::INT_ADD, NdVar::tmp(0, 4),
         {NdVar::reg(x86reg::RBP, 4), NdVar::cst(uint32_t(Output), 4)});
  emitOp(Setup, 0x1086, NdOp::STORE, {},
         {NdVar::reg(x86reg::RSP, 4), NdVar::tmp(0, 4)});
  Setup.InstructionBoundaries.back().OpCount = 3;
  auto &Call = F.Blocks[2];
  Call.Ops[0].Opcode = NdOp::INDIR_CALL;
  Call.Ops[0].Inputs[0] = NdVar::cst(0x4200, 4);
  Call.InstructionBoundaries[0].Immediate = 0x4200;
  Call.InstructionBoundaries[0].ControlFlags |=
      LowInstructionControlFlag::Indirect;
  auto &Resume = F.Blocks[3];
  Resume.Ops.erase(Resume.Ops.begin());
  Resume.Ops.pop_back();
  Resume.Ops[0].Inputs[1] = NdVar::cst(12, 4);
  Resume.Succs = {5};
  Resume.EndAddr = 0x110b;
  Resume.InstructionBoundaries = {{0x1108, 3, 0, 1}};
  return F;
}

void appendImportedStackStore(LowFunc &F) {
  F.Blocks[3].Succs = {10};
  LowBlock Next;
  Next.Id = 10;
  Next.StartAddr = 0x1180;
  Next.EndAddr = 0x118f;
  Next.Succs = {5};
  emitOp(Next, 0x1180, NdOp::INT_SUB, NdVar::reg(x86reg::RSP, 4),
         {NdVar::reg(x86reg::RSP, 4), NdVar::cst(4, 4)});
  emitOp(Next, 0x1180, NdOp::STORE, {},
         {NdVar::reg(x86reg::RSP, 4), NdVar::cst(0, 4)});
  emitOp(Next, 0x1182, NdOp::INDIR_CALL, NdVar::reg(x86reg::RAX, 4),
         {NdVar::cst(0x4300, 4)});
  // This later stack store needs the second import's returning ABI.
  // The output borrow may preserve a live binding, never restore one.
  emitOp(Next, 0x1188, NdOp::STORE, {},
         {NdVar::reg(x86reg::RSP, 4), NdVar::cst(37, 4)});
  Next.InstructionBoundaries = {
      {0x1180, 2, 0, 2}, {0x1182, 6, 2, 1}, {0x1188, 7, 3, 1}};
  auto &Call = Next.InstructionBoundaries[1];
  Call.Control = LowInstructionControl::Call;
  Call.ControlFlags =
      LowInstructionControlFlag::Call | LowInstructionControlFlag::Indirect;
  Call.Immediate = 0x4300;
  F.Blocks.push_back(std::move(Next));
}

void appendParentRaiseFilter(LowFunc &F, uint32_t Disposition) {
  auto &Chain = *F.ExceptionMetadata->Registration;
  Chain.Scopes = {{-1, 0x1800, 0x1120, false}};
  auto &Setup = F.Blocks[1];
  registration_filter_test::addStateStore(Setup, 0x1088, 0, Chain);
  Setup.EndAddr = 0x108f;
  auto &Filter = F.Blocks.emplace_back();
  Filter.Id = 11;
  Filter.StartAddr = 0x1800;
  Filter.EndAddr = 0x1806;
  emitOp(Filter, 0x1800, NdOp::COPY, NdVar::reg(x86reg::RAX, 4),
         {NdVar::cst(Disposition, 4)});
  emitOp(Filter, 0x1805, NdOp::RETURN, {}, {});
  Filter.InstructionBoundaries = {{0x1800, 5, 0, 1}, {0x1805, 1, 1, 1}};
  Filter.InstructionBoundaries.back().Control = LowInstructionControl::Return;
  Filter.InstructionBoundaries.back().ControlFlags =
      LowInstructionControlFlag::Return;
}
} // namespace

TEST(RegistrationStartupInfo, OutputOwnsItsWholePossibleWriteExtent) {
  const int32_t Outputs[] = {-108, -90, -24, -193, -68, -188, -189, -109};
  for (unsigned Protocol = 0; Protocol != 3; ++Protocol)
    for (unsigned Mode = 0; Mode != std::size(Outputs) + 1; ++Mode) {
      SCOPED_TRACE(::testing::Message() << Protocol << ' ' << Mode);
      const int32_t Output = Mode < std::size(Outputs) ? Outputs[Mode] : -108;
      auto F = makeStartupFrame(Protocol, Output);
      SEHJumpRuntime Runtime;
      Runtime.StartupInfo = [Mode, &Outputs](const LowOp &Op, size_t &) {
        return Mode < std::size(Outputs) && Op.Opcode == NdOp::INDIR_CALL &&
               Op.Addr == 0x1100;
      };
      RegistrationStateSolver Solver(F, Protocol ? 0x4000 : 0, 0, nullptr,
                                     nullptr, nullptr, nullptr, nullptr,
                                     nullptr, nullptr, &Runtime);
      const auto Result = Solver.run();
      const bool Expected = Mode == 0 || Mode == 5 || Mode == 7;
      EXPECT_EQ(Result.HasBoundSEHCallees, Expected);
      if (!Expected)
        continue;
      ASSERT_TRUE(Result.Complete);
      ASSERT_EQ(Result.SEHBoundCalls.size(), 1u);
      const auto &Bound = Result.SEHBoundCalls.front();
      EXPECT_EQ(Bound.CalleeKind,
                RegistrationSEHBoundCall::Kind::GetStartupInfoW);
      EXPECT_EQ(Bound.StackOffset, -192);
      ASSERT_EQ(Bound.Arguments.size(), 1u);
      EXPECT_EQ(Bound.Arguments[0].ArgumentKind,
                RegistrationSEHBoundArgument::Kind::Object);
      EXPECT_EQ(Bound.Arguments[0].Offset, Output);
      EXPECT_EQ(Bound.borrowedObjectBytes(), 68u);
    }
}

TEST(RegistrationStartupInfo,
     PossibleWritesPreserveUnwrittenPointerProvenance) {
  for (unsigned Protocol = 0; Protocol != 3; ++Protocol)
    for (int32_t Offset : {-108, -52, -48, -44})
      for (unsigned Width : {2u, 4u})
        for (bool Pointer : {false, true}) {
          SCOPED_TRACE(::testing::Message() << Protocol << ' ' << Offset << ' '
                                            << Width << ' ' << Pointer);
          auto F = makeStartupFrame(Protocol);
          auto &Setup = F.Blocks[1];
          emitOp(Setup, 0x1086, NdOp::INT_ADD, NdVar::tmp(8, 4),
                 {NdVar::reg(x86reg::RBP, 4), NdVar::cst(uint32_t(Offset), 4)});
          emitOp(Setup, 0x1086, NdOp::STORE, {},
                 {NdVar::tmp(8, 4), Pointer ? NdVar::reg(x86reg::RBP, Width)
                                            : NdVar::cst(0, Width)});
          Setup.InstructionBoundaries.back().OpCount += 2;
          auto &Resume = F.Blocks[3];
          emitOp(Resume, 0x1108, NdOp::INT_ADD, NdVar::tmp(8, 4),
                 {NdVar::reg(x86reg::RBP, 4), NdVar::cst(uint32_t(Offset), 4)});
          emitOp(Resume, 0x1108, NdOp::LOAD, NdVar::tmp(16, Width),
                 {NdVar::tmp(8, 4)});
          emitOp(Resume, 0x1108, NdOp::STORE, {},
                 {NdVar::cst(0x800000, 4), NdVar::tmp(16, Width)});
          Resume.InstructionBoundaries.back().OpCount += 3;
          SEHJumpRuntime Runtime;
          Runtime.StartupInfo = [](const LowOp &Op, size_t &) {
            return Op.Opcode == NdOp::INDIR_CALL && Op.Addr == 0x1100;
          };
          RegistrationStateSolver Solver(F, Protocol ? 0x4000 : 0, 0, nullptr,
                                         nullptr, nullptr, nullptr, nullptr,
                                         nullptr, nullptr, &Runtime);
          const auto Result = Solver.run();
          EXPECT_EQ(Result.Complete, !Pointer);
        }
}

TEST(RegistrationStartupInfo, EarlierImportWritesInvalidateTheOutputBorrow) {
  for (unsigned Protocol = 0; Protocol != 3; ++Protocol)
    for (unsigned Mutation = 0; Mutation != 4; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Protocol << ' ' << Mutation);
      auto F = makeStartupFrame(Protocol);
      auto &Setup = F.Blocks[1];
      const uint32_t Address = Mutation == 0   ? 0x4300
                               : Mutation == 1 ? 0x4200
                               : Mutation == 2 ? 0x4203
                                               : 0x41ff;
      emitOp(Setup, 0x1086, NdOp::STORE, {},
             {NdVar::cst(Address, 4), NdVar::cst(0, Mutation == 2 ? 1 : 4)});
      ++Setup.InstructionBoundaries.back().OpCount;
      SEHJumpRuntime Runtime;
      Runtime.ImportSlots.insert(0x4200);
      Runtime.StartupInfo = [](const LowOp &Op, size_t &) {
        return Op.Opcode == NdOp::INDIR_CALL && Op.Addr == 0x1100;
      };
      RegistrationStateSolver Solver(F, Protocol ? 0x4000 : 0, 0, nullptr,
                                     nullptr, nullptr, nullptr, nullptr,
                                     nullptr, nullptr, &Runtime);
      const auto Result = Solver.run();
      EXPECT_EQ(Result.HasBoundSEHCallees, Mutation == 0);
      if (!Mutation)
        EXPECT_TRUE(Result.Complete);
    }
}

TEST(RegistrationStartupInfo, CheckedOutputPreservesOnlyLiveImportBindings) {
  for (unsigned Protocol = 0; Protocol != 3; ++Protocol)
    for (unsigned Mutation = 0; Mutation != 6; ++Mutation) {
      SCOPED_TRACE(::testing::Message() << Protocol << ' ' << Mutation);
      auto F = makeStartupFrame(Protocol, Mutation == 4 ? -24 : -108);
      if (Mutation >= 1 && Mutation <= 3) {
        auto &Setup = F.Blocks[1];
        emitOp(Setup, 0x1086, NdOp::STORE, {},
               {NdVar::cst(Mutation == 1   ? 0x4400
                           : Mutation == 2 ? 0x4300
                                           : 0x4303,
                           4),
                NdVar::cst(0, Mutation == 3 ? 1 : 4)});
        ++Setup.InstructionBoundaries.back().OpCount;
      }
      appendImportedStackStore(F);
      const std::vector<RegistrationCalleeStackContract> Stacks = {
          {0x4200, 4, true}, {0x4300, 4, true}};
      SEHJumpRuntime Runtime;
      Runtime.ImportSlots.insert(0x4200);
      Runtime.StartupInfo = [Mutation](const LowOp &Op, size_t &) {
        return Mutation != 5 && Op.Opcode == NdOp::INDIR_CALL &&
               Op.Addr == 0x1100;
      };
      RegistrationStateSolver Solver(F, Protocol ? 0x4000 : 0, 0, nullptr,
                                     nullptr, &Stacks, nullptr, nullptr,
                                     nullptr, nullptr, &Runtime);
      const auto Result = Solver.run();
      EXPECT_EQ(Result.Complete, Mutation <= 1);
      EXPECT_EQ(Result.SEHBoundCalls.size(), Mutation <= 1 ? 1u : 0u);
    }
}

TEST(RegistrationCRTCall, CheckedControlFPKeepsTheNextImportBound) {
  for (bool NullOutput : {false, true}) {
    for (bool OverwriteImport : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << NullOutput << ' ' << OverwriteImport);
      auto F = makeStartupFrame(0);
      auto &Setup = F.Blocks[1];
      if (NullOutput)
        Setup.Ops.back().Inputs[1] = NdVar::cst(0, 4);
      for (unsigned Offset : {4u, 8u}) {
        emitOp(Setup, 0x1086, NdOp::INT_ADD, NdVar::tmp(0, 4),
               {NdVar::reg(x86reg::RSP, 4), NdVar::cst(Offset, 4)});
        emitOp(Setup, 0x1086, NdOp::STORE, {},
               {NdVar::tmp(0, 4), NdVar::cst(0, 4)});
        Setup.InstructionBoundaries.back().OpCount += 2;
      }
      if (OverwriteImport) {
        emitOp(Setup, 0x1086, NdOp::STORE, {},
               {NdVar::cst(0x4303, 4), NdVar::cst(0, 1)});
        ++Setup.InstructionBoundaries.back().OpCount;
      }
      // The original setup reserved sixteen bytes. _controlfp_s uses cdecl.
      F.Blocks[3].Ops.front().Inputs[1] = NdVar::cst(16, 4);
      appendImportedStackStore(F);
      const std::vector<RegistrationCalleeStackContract> Stacks = {
          {0x4200, 0, true}, {0x4300, 4, true}};
      SEHJumpRuntime Runtime;
      Runtime.ImportSlots.insert(0x4200);
      Runtime.ControlFP = [](const LowOp &Op, size_t &) {
        return Op.Opcode == NdOp::INDIR_CALL && Op.Addr == 0x1100;
      };
      RegistrationStateSolver Solver(F, 0, 0, nullptr, nullptr, &Stacks,
                                     nullptr, nullptr, nullptr, nullptr,
                                     &Runtime);
      EXPECT_EQ(Solver.run().Complete, !OverwriteImport);
    }
  }
}

TEST(RegistrationCRTCall, StandardStreamRequiresItsLiveArgumentAndImport) {
  struct Case {
    uint32_t Word;
    std::optional<uint32_t> Pushed;
    bool OverwriteImport;
    bool Complete;
  };
  for (const auto &C :
       {Case{0, 0, false, true}, Case{1, 1, false, true},
        Case{2, 2, false, true}, Case{1, 2, false, false},
        Case{3, std::nullopt, false, false}, Case{1, 1, true, false}}) {
    SCOPED_TRACE(::testing::Message() << C.Word << ' ' << C.OverwriteImport);
    auto F = makeStartupFrame(0);
    auto &Setup = F.Blocks[1];
    Setup.Ops.back().Inputs[1] = NdVar::cst(C.Word, 4);
    F.Blocks[2].InstructionBoundaries.front().Immediate.reset();
    if (C.OverwriteImport) {
      emitOp(Setup, 0x1086, NdOp::STORE, {},
             {NdVar::cst(0x4203, 4), NdVar::cst(0, 1)});
      ++Setup.InstructionBoundaries.back().OpCount;
    }
    F.Blocks[3].Ops.front().Inputs[1] = NdVar::cst(16, 4);
    appendImportedStackStore(F);
    const std::vector<RegistrationCalleeStackContract> Stacks = {
        {0x4200, 0, true}, {0x4300, 4, true}};
    SEHJumpRuntime Runtime;
    Runtime.StandardStreamIndex = [&](const LowBlock &, const LowOp &Op,
                                      va_t Slot, size_t &) {
      return Op.Addr == 0x1100 && Slot == 0x4200 ? C.Pushed : std::nullopt;
    };
    bool ReturnedStream = false;
    Runtime.Raise = [&](const LowOp &Op, const FrameState &Frame, size_t &) {
      if (Op.Addr == 0x1182) {
        const auto &EAX = Frame.Registers[x86reg::RAX / x86reg::GeneralRegStride];
        ReturnedStream |= EAX.StandardStream.has_value();
        if (C.Complete) {
          const auto Expected = FrameValue::standardStream(
              {0x4200, static_cast<uint8_t>(C.Word)});
          EXPECT_EQ(EAX, Expected);
          EXPECT_EQ(projectX86CallReturnValue(EAX), Expected);
          EXPECT_FALSE(EAX.preferredAddress());
        }
      }
      return false;
    };
    RegistrationStateSolver Solver(F, 0, 0, nullptr, nullptr, &Stacks, nullptr,
                                   nullptr, nullptr, nullptr, &Runtime);
    EXPECT_EQ(Solver.run().Complete, C.Complete);
    EXPECT_EQ(ReturnedStream, C.Complete);
  }
}

TEST(RegistrationCRTCall, InitializerNeedsItsLiveTableAndCallbackImports) {
  enum class Input {
    Original,
    ScalarBegin,
    DifferentEnd,
    ChangedImport,
    AdjacentWrite
  };
  for (const auto Change :
       {Input::Original, Input::ScalarBegin, Input::DifferentEnd,
        Input::ChangedImport, Input::AdjacentWrite}) {
    SCOPED_TRACE(static_cast<int>(Change));
    auto F = makeStartupFrame(0);
    auto &Setup = F.Blocks[1];
    Setup.Ops.back().Inputs[1] = Change == Input::ScalarBegin
                                     ? NdVar::scalar(0x4500, 4)
                                     : NdVar::dataAddress(0x4500, 4);
    emitOp(Setup, 0x1086, NdOp::INT_ADD, NdVar::tmp(1, 4),
           {NdVar::reg(x86reg::RSP, 4), NdVar::cst(4, 4)});
    emitOp(Setup, 0x1086, NdOp::STORE, {},
           {NdVar::tmp(1, 4),
            NdVar::dataAddress(Change == Input::DifferentEnd ? 0x4504 : 0x4508,
                               4)});
    Setup.InstructionBoundaries.back().OpCount += 2;
    if (Change == Input::ChangedImport || Change == Input::AdjacentWrite) {
      const va_t Address = Change == Input::ChangedImport ? 0x4403 : 0x4404;
      emitOp(Setup, 0x1086, NdOp::STORE, {},
             {NdVar::dataAddress(Address, 4), NdVar::cst(0, 1)});
      ++Setup.InstructionBoundaries.back().OpCount;
    }
    F.Blocks[3].Ops.front().Inputs[1] = NdVar::cst(16, 4);
    appendImportedStackStore(F);
    const std::vector<RegistrationCalleeStackContract> Stacks = {
        {0x4200, 0, true}, {0x4300, 4, true}};
    SEHJumpRuntime Runtime;
    Runtime.InitializerSlots.insert(0x4200);
    Runtime.InitializerBindings =
        [](const LowBlock &, const LowOp &Call, va_t Slot,
           size_t &) -> std::optional<CRTInitializerBindings> {
      if (Call.Addr != 0x1100 || Slot != 0x4200)
        return std::nullopt;
      return CRTInitializerBindings{{0x4500, 0x4508}, {Slot, 0x4400}};
    };
    RegistrationStateSolver Solver(F, 0, 0, nullptr, nullptr, &Stacks, nullptr,
                                   nullptr, nullptr, nullptr, &Runtime);
    EXPECT_EQ(Solver.run().Complete,
              Change == Input::Original || Change == Input::AdjacentWrite);
  }
}

TEST(RegistrationFilterState, ParentRaiseWrapperNeedsAClosedLocalSearch) {
  enum class Change {
    None,
    ExternalSearch,
    MissingDispatch,
    WiderRead,
    StaleImport,
    UnrelatedImportWrite,
    UntrackedLaterImport,
    DifferentRaiseImport
  };
  for (Change C :
       {Change::None, Change::ExternalSearch, Change::MissingDispatch,
        Change::WiderRead, Change::StaleImport, Change::UnrelatedImportWrite,
        Change::UntrackedLaterImport, Change::DifferentRaiseImport}) {
    SCOPED_TRACE(int(C));
    auto F = makeStartupFrame(0);
    auto &Setup = F.Blocks[1];
    constexpr uint32_t Code = 0xc0000095;
    Setup.Ops.back().Inputs[1] = NdVar::cst(Code, 4);
    if (C == Change::StaleImport || C == Change::UnrelatedImportWrite ||
        C == Change::UntrackedLaterImport) {
      emitOp(Setup, 0x1086, NdOp::STORE, {},
             {NdVar::cst(C == Change::StaleImport ? 0x4203 : 0x4403, 4),
              NdVar::cst(0, 1)});
      ++Setup.InstructionBoundaries.back().OpCount;
    }
    auto &Call = F.Blocks[2];
    Call.Ops.front().Opcode = NdOp::CALL;
    Call.Ops.front().Inputs[0] = NdVar::cst(0x3000, 4);
    Call.InstructionBoundaries.front().Immediate = 0x3000;
    Call.InstructionBoundaries.front().ControlFlags =
        LowInstructionControlFlag::Call;
    F.Blocks[3].Ops.front().Inputs[1] = NdVar::cst(16, 4);
    appendImportedStackStore(F);

    appendParentRaiseFilter(F, C == Change::ExternalSearch ? 0 : UINT32_MAX);

    std::vector<RegistrationCalleeStackContract> Stacks{
        {0x3000, 0, false}, {0x4300, 4, true}, {0x4400, 0, true}};
    Stacks.front().RequiredImports = {0x4200};
    Stacks.front().StackPopRequiresCallerWord = true;
    SEHJumpRuntime Runtime;
    Runtime.ImportSlots.insert(0x4200);
    if (C != Change::UntrackedLaterImport)
      Runtime.ImportSlots.insert(0x4300);
    Runtime.RaiseWrapper = [C](const LowOp &Op, va_t Slot,
                               const FrameState &Frame,
                               const std::set<int32_t> &,
                               ConditionalCallResult &Invocation, size_t &) {
      if (Op.Addr != 0x1100 || Slot != 0x4200 ||
          Frame.load(-192, 4) != FrameValue::constant(Code))
        return false;
      Invocation.StackPopBytes = 0;
      if (C != Change::MissingDispatch)
        Invocation.Dispatch = ConditionalDispatch{
            SEHExceptionOrigin{0x3010, 0, Code},
            C == Change::WiderRead ? 16 : 12,
            C == Change::DifferentRaiseImport ? 0x4400u : 0x4200u};
      return true;
    };
    RegistrationStateSolver Solver(F, 0, 0, nullptr, nullptr, &Stacks, nullptr,
                                   nullptr, nullptr, nullptr, &Runtime);
    EXPECT_EQ(Solver.run().Complete,
              C == Change::None || C == Change::UnrelatedImportWrite);
  }
}

TEST(RegistrationFilterState, FreshRaiseBindingNeedsTheReturningFilterEffects) {
  enum class Change { None, ExternalSearch, Noncontinuable, PriorImportWrite };
  for (Change C : {Change::None, Change::ExternalSearch, Change::Noncontinuable,
                   Change::PriorImportWrite}) {
    SCOPED_TRACE(int(C));
    auto F = makeStartupFrame(0);
    auto &Setup = F.Blocks[1];
    constexpr uint32_t Code = 0xc0000095;
    Setup.Ops.back().Inputs[1] = NdVar::cst(Code, 4);
    for (int32_t Offset : {4, 8, 12}) {
      emitOp(Setup, 0x1086, NdOp::INT_ADD, NdVar::tmp(0, 4),
             {NdVar::reg(x86reg::RSP, 4), NdVar::cst(Offset, 4)});
      emitOp(Setup, 0x1086, NdOp::STORE, {},
             {NdVar::tmp(0, 4),
              NdVar::cst(Offset == 4 && C == Change::Noncontinuable, 4)});
      Setup.InstructionBoundaries.back().OpCount += 2;
    }
    if (C == Change::PriorImportWrite) {
      emitOp(Setup, 0x1086, NdOp::STORE, {},
             {NdVar::cst(0x4403, 4), NdVar::cst(0, 1)});
      ++Setup.InstructionBoundaries.back().OpCount;
    }
    auto &Call = F.Blocks[2];
    Call.EndAddr = 0x1106;
    Call.InstructionBoundaries.front().Size = 6;
    auto &Resume = F.Blocks[3];
    Resume.StartAddr = Resume.Ops.front().Addr = 0x1106;
    Resume.EndAddr = 0x1109;
    Resume.InstructionBoundaries.front().Address = Resume.StartAddr;
    Resume.Ops.front().Inputs[1] = NdVar::cst(0, 4);
    appendImportedStackStore(F);
    appendParentRaiseFilter(F, C == Change::ExternalSearch ? 0 : UINT32_MAX);
    const std::vector<RegistrationCalleeStackContract> Stacks{
        {0x4200, 16, true}, {0x4300, 4, true}, {0x4400, 0, true}};
    SEHJumpRuntime Runtime;
    Runtime.ImportSlots.insert(0x4200);
    Runtime.Raise = [Code](const LowOp &Op, const FrameState &Frame, size_t &) {
      return Op.Addr == 0x1100 && Op.Opcode == NdOp::INDIR_CALL &&
             Frame.load(-192, 4).Constant == Code &&
             Frame.load(-184, 4).Constant == 0 &&
             Frame.load(-180, 4).Constant == 0;
    };
    RegistrationStateSolver Solver(F, 0, 0, nullptr, nullptr, &Stacks, nullptr,
                                   nullptr, nullptr, nullptr, &Runtime);
    EXPECT_EQ(Solver.run().Complete, C == Change::None);
  }
}

TEST(RegistrationStartupInfo, CallsNeedIndependentRuntimeBindingEffects) {
  enum class CallKind { None, Ordinary, Indirect, Veneer };
  struct Case {
    CallKind Kind;
    bool Preserves;
  };
  constexpr Case Cases[] = {
      {CallKind::None, false},    {CallKind::Ordinary, false},
      {CallKind::Ordinary, true}, {CallKind::Indirect, false},
      {CallKind::Indirect, true}, {CallKind::Veneer, false},
      {CallKind::Veneer, true}};
  for (unsigned Protocol = 0; Protocol != 3; ++Protocol)
    for (const auto &C : Cases) {
      SCOPED_TRACE(Protocol);
      SCOPED_TRACE(::testing::Message() << int(C.Kind) << ' ' << C.Preserves);
      auto F = makeStartupFrame(Protocol);
      std::vector<RegistrationCalleeStackContract> Stacks;
      if (C.Kind != CallKind::None) {
        const bool Imported = C.Kind != CallKind::Ordinary;
        const bool Indirect = C.Kind == CallKind::Indirect;
        const va_t Target = C.Kind == CallKind::Veneer ? 0x4400 : 0x4300;
        LowBlock Call;
        Call.Id = 10;
        Call.StartAddr = Imported ? 0x106d : 0x1070;
        Call.EndAddr = Indirect ? 0x1076 : 0x1075;
        Call.Succs = F.Blocks[0].Succs;
        if (Imported) {
          emitOp(Call, 0x106d, NdOp::INT_SUB, NdVar::reg(x86reg::RSP, 4),
                 {NdVar::reg(x86reg::RSP, 4), NdVar::cst(4, 4)});
          Call.InstructionBoundaries = {{0x106d, 3, 0, 1}};
        }
        emitOp(Call, 0x1070, Indirect ? NdOp::INDIR_CALL : NdOp::CALL, {},
               {NdVar::cst(Target, 4)});
        Call.InstructionBoundaries.push_back(
            {0x1070, uint8_t(Indirect ? 6 : 5), uint32_t(Imported), 1});
        auto &Insn = Call.InstructionBoundaries.back();
        Insn.Control = LowInstructionControl::Call;
        Insn.ControlFlags = LowInstructionControlFlag::Call;
        if (Indirect)
          Insn.ControlFlags |= LowInstructionControlFlag::Indirect;
        Insn.Immediate = Target;
        F.Blocks[0].Succs = {10};
        F.Blocks.push_back(std::move(Call));
        RegistrationCalleeStackContract Stack{Target, Imported ? 4u : 0u,
                                              Indirect};
        Stack.ImportVeneer = C.Kind == CallKind::Veneer;
        if (Stack.ImportVeneer)
          Stack.RequiredImports = {0x4300};
        Stack.PreservesImportBindings = C.Preserves;
        Stacks.push_back(std::move(Stack));
      }
      SEHJumpRuntime Runtime;
      Runtime.ImportSlots.insert(0x4200);
      Runtime.StartupInfo = [](const LowOp &Op, size_t &) {
        return Op.Opcode == NdOp::INDIR_CALL && Op.Addr == 0x1100;
      };
      RegistrationStateSolver Solver(F, Protocol ? 0x4000 : 0, 0, nullptr,
                                     nullptr, &Stacks, nullptr, nullptr,
                                     nullptr, nullptr, &Runtime);
      const auto Result = Solver.run();
      const bool Preserved = C.Kind == CallKind::None || C.Preserves;
      EXPECT_EQ(Result.HasBoundSEHCallees, Preserved);
      if (Preserved)
        EXPECT_TRUE(Result.Complete);
    }
}

TEST(RegistrationStartupInfo, LaterIterationsRevokeEarlierRuntimeReceipts) {
  for (bool Loop : {false, true}) {
    SCOPED_TRACE(Loop);
    auto F = makeStartupFrame(0);
    // An explicit physical stack restoration remains valid even when the
    // preceding call no longer has an authenticated imported ABI.
    auto &Resume = F.Blocks[3];
    Resume.Ops[0].Inputs[0] = NdVar::reg(x86reg::RBP, 4);
    Resume.Ops[0].Inputs[1] = NdVar::cst(uint32_t(-176), 4);
    if (Loop) {
      Resume.Succs = {5, 10};
      LowBlock Call;
      Call.Id = 10;
      Call.StartAddr = 0x1180;
      Call.EndAddr = 0x1185;
      Call.Succs = {11};
      emitOp(Call, 0x1180, NdOp::CALL, {}, {NdVar::cst(0x4300, 4)});
      Call.InstructionBoundaries = {{0x1180, 5, 0, 1}};
      Call.InstructionBoundaries[0].Control = LowInstructionControl::Call;
      Call.InstructionBoundaries[0].Immediate = 0x4300;
      F.Blocks.push_back(std::move(Call));
      LowBlock Reset;
      Reset.Id = 11;
      Reset.StartAddr = 0x1190;
      Reset.EndAddr = 0x1199;
      Reset.Succs = {2};
      emitOp(Reset, 0x1190, NdOp::INT_ADD, NdVar::reg(x86reg::RSP, 4),
             {NdVar::reg(x86reg::RBP, 4), NdVar::cst(uint32_t(-192), 4)});
      emitOp(Reset, 0x1193, NdOp::INT_ADD, NdVar::tmp(0, 4),
             {NdVar::reg(x86reg::RBP, 4), NdVar::cst(uint32_t(-108), 4)});
      emitOp(Reset, 0x1196, NdOp::STORE, {},
             {NdVar::reg(x86reg::RSP, 4), NdVar::tmp(0, 4)});
      Reset.InstructionBoundaries = {
          {0x1190, 3, 0, 1}, {0x1193, 3, 1, 1}, {0x1196, 3, 2, 1}};
      F.Blocks.push_back(std::move(Reset));
    }
    const std::vector<RegistrationCalleeStackContract> Stacks = {
        {0x4300, 0, false}};
    SEHJumpRuntime Runtime;
    Runtime.ImportSlots.insert(0x4200);
    Runtime.StartupInfo = [](const LowOp &Op, size_t &) {
      return Op.Opcode == NdOp::INDIR_CALL && Op.Addr == 0x1100;
    };
    RegistrationStateSolver Solver(F, 0, 0, nullptr, nullptr, &Stacks, nullptr,
                                   nullptr, nullptr, nullptr, &Runtime);
    const auto Result = Solver.run();
    EXPECT_EQ(Result.SEHBoundCallsComplete, !Loop);
    EXPECT_EQ(Result.SEHBoundCalls.size(), Loop ? 0u : 1u);
  }
}
