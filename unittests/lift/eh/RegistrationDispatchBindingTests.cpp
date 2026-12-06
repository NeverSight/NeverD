//===- RegistrationDispatchBindingTests.cpp - C++ catch import bindings ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Checks which import bindings a proved C++ dispatch lends to a catch, and
/// that the proof never withdraws a binding the parent keeps without it.

#include "../../../lib/ir/low/X86/RegistrationStateSolver.h"
#include "RegistrationRealignedTestUtils.h"
#include "RegistrationStateTestUtils.h"
#include "gtest/gtest.h"

#include "neverd/ir/RegistrationState.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <vector>

using namespace neverd;
using namespace neverd::registration_test;

namespace {
constexpr va_t ThrowVA = 0x2100;
constexpr va_t ImportSlot = 0x3000;

std::vector<RegistrationCalleeFrameContract> throwContracts() {
  std::vector<RegistrationCalleeFrameContract> Callees(1);
  auto &Throw = Callees.front();
  Throw.Target = ThrowVA;
  Throw.CalleeKind = RegistrationCalleeFrameContract::Kind::PrivateThrow;
  Throw.DoesNotReturn = true;
  Throw.ThrownTypeVA = 0x4000;
  Throw.ThrownObjectSize = 4;
  Throw.RequiredImports = {ImportSlot};
  return Callees;
}

registration_state::CxxCallerProof closedDispatch(bool Present = true) {
  registration_state::CxxCallerProof Proof;
  Proof.ImportSlots.insert(ImportSlot);
  if (Present)
    Proof.ProveDispatchCall =
        [](const LowOp &, const RegistrationCalleeFrameContract &,
           const RegistrationCallFrameEffect &, size_t &) { return true; };
  Proof.ProveDispatchMemory = [](const LowOp &Op, const auto &, size_t &) {
    return Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS;
  };
  return Proof;
}

RegistrationStateAnalysis
solve(const LowFunc &Function,
      const std::vector<RegistrationCalleeFrameContract> &Callees,
      const registration_state::CxxCallerProof &Proof) {
  registration_state::RegistrationStateSolver Solver(
      Function, 0, 0, &Callees, nullptr, nullptr, nullptr, nullptr, nullptr,
      nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &Proof);
  return Solver.run();
}

bool hasCall(const RegistrationStateAnalysis &States, va_t Address) {
  return llvm::any_of(States.CallFrameEffects, [&](const auto &Call) {
    return Call.Address == Address;
  });
}

/// Appends one five-byte instruction per op, in the style of the fixtures.
struct Emitter {
  LowBlock &Block;
  void next(NdOp Opcode, NdVar Output, std::initializer_list<NdVar> Inputs) {
    const va_t Address = Block.EndAddr;
    Block.InstructionBoundaries.push_back({Address, 5});
    emitOp(Block, Address, Opcode, Output, Inputs);
    Block.EndAddr = Address + 5;
  }
  void throwCall() {
    next(NdOp::CALL, NdVar::reg(x86reg::RAX, 4), {NdVar::cst(ThrowVA, 4)});
    auto &Call = Block.InstructionBoundaries.back();
    Call.Control = LowInstructionControl::Call;
    Call.ControlFlags =
        LowInstructionControlFlag::Call | LowInstructionControlFlag::NoReturn;
  }
};

void renumber(LowFunc &Function) {
  for (auto &Block : Function.Blocks)
    for (size_t I = 0; I != Block.Ops.size(); ++I)
      Block.Ops[I].Seq = int(I);
}

enum class EBPCase {
  Closed,
  ParentFault,
  HandlerFault,
  ContinuationFault,
  ParentIATStore,
  NoDispatchProof,
};

struct EBPContinuation {
  LowFunc Function;
  va_t ContinuationThrow = 0;
};

/// An EBP frame throws from its try, its catch returns, and the continuation
/// leaves the catch state, then throws again through the same IAT slot.
EBPContinuation ebpContinuation(EBPCase Case) {
  EBPContinuation Result;
  auto &F = Result.Function;
  F = makeCxxCatchContinuation();
  std::erase_if(F.ExceptionMetadata->Registration->TryLevelStores,
                [](const auto &Store) { return Store.StoreVA == 0x1020; });
  const auto Fault = [](LowBlock &Block, va_t Address, size_t At) {
    LowBlock Extra;
    emitOp(Extra, Address, NdOp::LOAD, NdVar::tmp(91, 4), {NdVar::cst(0, 4)});
    Block.Ops.insert(Block.Ops.begin() + At, Extra.Ops.front());
  };
  auto &Try = F.Blocks[2];
  Try.Ops.clear();
  Try.Succs.clear();
  Try.InstructionBoundaries.clear();
  Try.EndAddr = Try.StartAddr;
  Emitter{Try}.throwCall();
  LowBlock Again;
  Again.Id = 7;
  Again.StartAddr = Again.EndAddr = F.Blocks[6].EndAddr;
  F.Blocks[6].Succs = {7};
  Emitter Continuation{Again};
  if (Case == EBPCase::ContinuationFault)
    Continuation.next(NdOp::LOAD, NdVar::tmp(91, 4), {NdVar::cst(0, 4)});
  Continuation.throwCall();
  Result.ContinuationThrow = Again.InstructionBoundaries.back().Address;
  F.Blocks.push_back(std::move(Again));
  if (Case == EBPCase::ParentFault)
    Fault(F.Blocks[1], 0x1013, 3);
  if (Case == EBPCase::HandlerFault)
    Fault(F.Blocks[5], 0x1800, 0);
  if (Case == EBPCase::ParentIATStore) {
    LowBlock Extra;
    emitOp(Extra, 0x1013, NdOp::STORE, {},
           {NdVar::cst(ImportSlot + 1, 4), NdVar::cst(0, 1)});
    F.Blocks[1].Ops.insert(F.Blocks[1].Ops.begin() + 3, Extra.Ops.front());
  }
  renumber(F);
  return Result;
}

TEST(RegistrationDispatchBinding,
     ParentKeepsOrdinaryImportsAndCatchesStayStrict) {
  const auto Callees = throwContracts();
  for (auto Case : {EBPCase::Closed, EBPCase::ParentFault,
                    EBPCase::HandlerFault, EBPCase::ContinuationFault,
                    EBPCase::ParentIATStore, EBPCase::NoDispatchProof}) {
    SCOPED_TRACE(unsigned(Case));
    const auto Fixture = ebpContinuation(Case);
    const auto States = solve(Fixture.Function, Callees,
                              closedDispatch(Case != EBPCase::NoDispatchProof));
    if (Case == EBPCase::Closed)
      ASSERT_TRUE(States.Complete)
          << (States.Diagnostics.empty() ? "" : States.Diagnostics.front());
    // An unproved parent access ends only catch inheritance. The parent's own
    // throw keeps its ordinary binding unless a store can reach the IAT slot.
    EXPECT_EQ(hasCall(States, 0x1020), Case != EBPCase::ParentIATStore);
    // The continuation's binding came through the catch. Any unproved access
    // on its way, in the parent, handler or continuation itself, withdraws it.
    EXPECT_EQ(hasCall(States, Fixture.ContinuationThrow),
              Case == EBPCase::Closed);
  }
}

enum class RealignedCase {
  Closed,
  EntryBelowStack,
  ArgumentRead,
  AlignedTopCrossing,
  CallerPCStore,
  WideRead,
  IATStore,
  CatchFault,
  Reordered,
};

struct RealignedCatch {
  LowFunc Function;
  va_t ParentThrow = 0;
  va_t CatchThrow = 0;
};

/// LLVM's realigned frame: the prologue pushes through entry EBP, the body
/// addresses the aligned allocation through ESI, and the catch reloads entry
/// EBP from the saved parent cell before it throws through the IAT.
RealignedCatch realignedCatch(RealignedCase Case) {
  RealignedCatch Result;
  auto &F = Result.Function;
  F = makeRealignedRegistrationFrame();
  auto &EH = *F.ExceptionMetadata;
  EH.CodeRange.End = 0x2000;
  EH.Cxx->MaxState = 2;
  EH.Cxx->UnwindMap.resize(2, {-1, 0, CxxUnwindAction::ActionKind::None});
  CxxTryBlock Try;
  Try.TryLow = Try.TryHigh = 0;
  Try.CatchHigh = 1;
  Try.Handlers.emplace_back().HandlerVA = 0x1800;
  EH.Cxx->TryBlocks = {Try};
  const auto SP = NdVar::reg(x86reg::RSP, 4);
  const auto FP = NdVar::reg(x86reg::RBP, 4);
  const auto Local = NdVar::reg(x86reg::RSI, 4);
  const auto Tmp = NdVar::reg(x86reg::RDX, 4);

  if (Case == RealignedCase::EntryBelowStack) {
    // After `push ebx` ESP is at entry -4: entry -8 is not allocated until
    // `push edi`, so this store is no closed frame access.
    auto &Entry = F.Blocks[0];
    const auto Pushed = llvm::find_if(
        Entry.Ops, [](const LowOp &Op) { return Op.Addr == 0x1004; });
    EXPECT_NE(Pushed, Entry.Ops.end());
    LowBlock Early;
    emitOp(Early, 0x1003, NdOp::INT_ADD, Tmp,
           {FP, NdVar::cst(uint32_t(-8), 4)});
    emitOp(Early, 0x1003, NdOp::STORE, {}, {Tmp, NdVar::cst(0, 4)});
    Entry.Ops.insert(Pushed, Early.Ops.begin(), Early.Ops.end());
  }

  LowBlock Throw;
  Throw.Id = 4;
  Throw.StartAddr = Throw.EndAddr = 0x1070;
  Emitter Parent{Throw};
  if (Case == RealignedCase::ArgumentRead) {
    Parent.next(NdOp::INT_ADD, Tmp, {FP, NdVar::cst(8, 4)});
    Parent.next(NdOp::LOAD, NdVar::tmp(91, 4), {Tmp});
  }
  if (Case == RealignedCase::AlignedTopCrossing) {
    Parent.next(NdOp::INT_ADD, Tmp, {Local, NdVar::cst(62, 4)});
    Parent.next(NdOp::LOAD, NdVar::tmp(91, 4), {Tmp});
  }
  if (Case == RealignedCase::CallerPCStore) {
    Parent.next(NdOp::INT_ADD, Tmp, {FP, NdVar::cst(4, 4)});
    Parent.next(NdOp::STORE, {}, {Tmp, NdVar::cst(0, 4)});
  }
  if (Case == RealignedCase::WideRead)
    Parent.next(NdOp::LOAD, NdVar::tmp(91, 8), {Local});
  if (Case == RealignedCase::IATStore)
    Parent.next(NdOp::STORE, {}, {NdVar::cst(ImportSlot, 4), NdVar::cst(0, 4)});
  Parent.throwCall();
  Result.ParentThrow = Throw.InstructionBoundaries.back().Address;
  F.Blocks[2].Succs = {4};

  LowBlock Catch;
  Catch.Id = 5;
  Catch.StartAddr = Catch.EndAddr = 0x1800;
  Emitter Handler{Catch};
  Handler.next(NdOp::INT_SUB, SP, {SP, NdVar::cst(4, 4)});
  Handler.next(NdOp::STORE, {}, {SP, FP});
  Handler.next(NdOp::INT_ADD, Local, {FP, NdVar::cst(uint32_t(-60), 4)});
  Handler.next(NdOp::INT_ADD, Tmp, {Local, NdVar::cst(40, 4)});
  Handler.next(NdOp::LOAD, FP, {Tmp});
  Handler.next(NdOp::INT_ADD, Tmp, {Local, NdVar::cst(44, 4)});
  Handler.next(NdOp::STORE, {}, {Tmp, SP});
  if (Case == RealignedCase::CatchFault)
    Handler.next(NdOp::LOAD, NdVar::tmp(91, 4), {NdVar::cst(0, 4)});
  Handler.throwCall();
  Result.CatchThrow = Catch.InstructionBoundaries.back().Address;

  F.Blocks.push_back(std::move(Throw));
  F.Blocks.push_back(std::move(Catch));
  if (Case == RealignedCase::Reordered)
    std::reverse(F.Blocks.begin(), F.Blocks.end());
  renumber(F);
  return Result;
}

TEST(RegistrationDispatchBinding,
     RealignedCatchInheritsOnlyClosedFrameAccesses) {
  const auto Callees = throwContracts();
  for (auto Case :
       {RealignedCase::Closed, RealignedCase::EntryBelowStack,
        RealignedCase::ArgumentRead, RealignedCase::AlignedTopCrossing,
        RealignedCase::CallerPCStore, RealignedCase::WideRead,
        RealignedCase::IATStore, RealignedCase::CatchFault,
        RealignedCase::Reordered}) {
    SCOPED_TRACE(unsigned(Case));
    const auto Fixture = realignedCatch(Case);
    const auto States = solve(Fixture.Function, Callees, closedDispatch());
    const bool Closed =
        Case == RealignedCase::Closed || Case == RealignedCase::Reordered;
    if (Closed)
      ASSERT_TRUE(States.Complete)
          << (States.Diagnostics.empty() ? "" : States.Diagnostics.front());
    // Entry-EBP pushes, aligned locals and the saved parent cell are closed.
    // Arguments, cells above the aligned top, the caller PC as a store,
    // wide accesses, IAT stores and a fault in the catch itself are not.
    EXPECT_EQ(hasCall(States, Fixture.CatchThrow), Closed);
    // Only an IAT store, or a coordinate the frame cannot place, also takes
    // the parent's own ordinary binding.
    if (Case == RealignedCase::Closed ||
        Case == RealignedCase::EntryBelowStack ||
        Case == RealignedCase::ArgumentRead ||
        Case == RealignedCase::WideRead || Case == RealignedCase::CatchFault)
      EXPECT_TRUE(hasCall(States, Fixture.ParentThrow));
    if (Case == RealignedCase::IATStore)
      EXPECT_FALSE(hasCall(States, Fixture.ParentThrow));
  }
}

} // namespace
