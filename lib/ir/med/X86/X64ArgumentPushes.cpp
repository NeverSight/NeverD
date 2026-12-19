//===- X64ArgumentPushes.cpp - Counted stack arguments --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A loop pushing a record one word at a time defines more call operands
/// than there are stores in its body. Keep the architecture's ordered loads
/// and stores, including their possible aliases, in the common source IR.
//===----------------------------------------------------------------------===//

#include "X64ArgumentPushes.h"

#include "neverd/Limits.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
namespace {

bool scalar(const NdVar &V, unsigned Size) {
  return V.isConst() && V.Size == Size && V.AddressOwnerVA == InvalidVA &&
         (V.Provenance == ConstantAddressProvenance::Unknown ||
          V.Provenance == ConstantAddressProvenance::Scalar);
}

bool noAlternateEntry(const LowFunc &Func, const LowBlock &Block) {
  return Block.Id > 0 && Block.StartAddr != Func.Entry &&
         Block.ExceptionalPreds.empty() &&
         !Func.ModuleAnalysisRoots.contains(Block.StartAddr) &&
         !Func.OrdinaryModuleAnalysisRoots.contains(Block.StartAddr);
}

bool checkedInstructions(const LowBlock &Block) {
  if (auto E = validateLowInstructionBoundaries(
          Block, LowInstructionBoundaryRequirement::Required)) {
    llvm::consumeError(std::move(E));
    return false;
  }
  return true;
}

// The last instruction before the loop initializes a 32-bit counter and
// clears the other half. Do not carry a constant through an intervening
// call, an alternate entry or a partial register write.
std::optional<unsigned> pushCount(const LowBlock &Before,
                                  const LowBlock &Body) {
  constexpr auto Word = x86reg::GeneralRegStride;
  if (Before.Ops.size() < 2 || Body.Ops.size() < 2 ||
      !checkedInstructions(Before) || !checkedInstructions(Body))
    return {};
  const auto &Init = Before.Ops[Before.Ops.size() - 2];
  const auto &Extend = Before.Ops.back();
  const auto Counter = Init.Output;
  if (Init.Opcode != NdOp::COPY || Init.NumInputs != 1 || !Counter.isReg() ||
      Counter.Size != 4 || !x86reg::isGeneralRegOffset(Counter.Offset) ||
      Counter.Offset == x86reg::RSP || !scalar(Init.Inputs[0], Counter.Size) ||
      !Init.Inputs[0].Offset || Init.Inputs[0].Offset > limits::kMaxCallArgs ||
      Extend.Addr != Init.Addr || Extend.Opcode != NdOp::INT_ZEXT ||
      Extend.NumInputs != 1 || Extend.Inputs[0] != Counter ||
      Extend.Output != NdVar::reg(Counter.Offset, Word))
    return {};
  const auto &Jump = Body.Ops.back();
  const auto &Test = Body.Ops[Body.Ops.size() - 2];
  const auto Zero = NdVar::reg(x86reg::ZF, 1);
  if (Jump.Opcode != NdOp::COND_BR || Jump.NumInputs != 2 ||
      !Jump.Inputs[0].isConst() || Jump.Inputs[0].Offset != Body.StartAddr ||
      Test.Addr != Jump.Addr || Test.Opcode != NdOp::BOOL_NOT ||
      Test.NumInputs != 1 || Test.Inputs[0] != Zero || !Test.Output.isTemp() ||
      Test.Output.Size != 1 || Jump.Inputs[1] != Test.Output)
    return {};

  const auto SP = NdVar::reg(x86reg::RSP, Word);
  bool Pushed = false, Stored = false;
  bool Decremented = false, Compared = false, Widened = false;
  for (const auto &Op : llvm::drop_end(Body.Ops, 2)) {
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return {};
    // Restrict the body to ordinary integer data flow, a word load and
    // the push. An intrinsic, a second store or a hidden transfer ends it.
    switch (Op.Opcode) {
    case NdOp::STORE:
      if (Stored || !Pushed || Op.NumInputs != 2 || Op.Inputs[0] != SP ||
          Op.Inputs[1].Size != Word || Op.Output.Size)
        return {};
      Stored = true;
      continue;
    case NdOp::LOAD:
      if (Op.NumInputs != 1 || Op.Output.Size != Word ||
          Op.Inputs[0].Size != Word || !Op.Output.isTemp())
        return {};
      break;
    case NdOp::COPY:
    case NdOp::INT_SUB:
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_LESS:
    case NdOp::INT_SBOR:
    case NdOp::INT_ZEXT:
    case NdOp::SUBBYTES:
    case NdOp::POPCOUNT:
    case NdOp::INT_AND:
    case NdOp::INT_XOR:
      break;
    default:
      return {};
    }
    const auto &Out = Op.Output;
    if (Out.isTemp())
      continue;
    if (!Out.isReg())
      return {};
    if (Out.Offset >= x86reg::CF && Out.Offset <= x86reg::OF && Out.Size == 1) {
      if (Out == Zero)
        Compared = Decremented && Op.Opcode == NdOp::INT_EQUAL &&
                   Op.NumInputs == 2 && Op.Inputs[0] == Counter &&
                   scalar(Op.Inputs[1], Counter.Size) && !Op.Inputs[1].Offset;
      continue;
    }
    if (!x86reg::isGeneralRegOffset(Out.Offset) || Out.Size > Word)
      return {};
    if (Out.Offset == Counter.Offset && Out.Size == Word) {
      if (!Decremented || Widened || Op.Opcode != NdOp::INT_ZEXT ||
          Op.NumInputs != 1 || Op.Inputs[0] != Counter)
        return {};
      Widened = true;
      continue;
    }
    if (Out.Offset != Counter.Offset && Out.Offset != SP.Offset)
      continue;
    if (Op.Opcode != NdOp::INT_SUB || Op.NumInputs != 2 ||
        Op.Inputs[0] != Out || !scalar(Op.Inputs[1], Out.Size))
      return {};
    if (Out == Counter && !Decremented && Op.Inputs[1].Offset == 1)
      Decremented = true;
    else if (Out == SP && !Pushed && Op.Inputs[1].Offset == Word)
      Pushed = true;
    else
      return {};
  }
  if (!Stored || !Compared || !Widened)
    return {};
  return static_cast<unsigned>(Init.Inputs[0].Offset);
}

} // namespace

void X64ArgumentPushes::find(const LowFunc &Func,
                             llvm::function_ref<bool(va_t)> AddressTaken) {
  Loops.clear();
  if (!Func.hasCompleteLiftCoverage() ||
      !Func.UnsafeIndirectBranchAddresses.empty() ||
      Func.DecodedInstructionCount > limits::kMaxSSABuildOps)
    return;
  const auto &Blocks = Func.Blocks;
  const auto Valid = [&](int Id) {
    return Id >= 0 && size_t(Id) < Blocks.size() && Blocks[Id].Id == Id;
  };
  // Charge the original and projected operations against the ordinary
  // function budget. Nothing has changed if an oversized body declines.
  size_t Remaining = limits::kMaxSSAFunctionOps;
  for (const auto &Body : Blocks) {
    if (Body.Ops.size() > Remaining) {
      Loops.clear();
      return;
    }
    Remaining -= Body.Ops.size();
    if (Body.Succs.size() != 2 || Body.Preds.size() != 2 ||
        !Body.hasSucc(Body.Id) || !Valid(Body.Id) ||
        &Blocks[Body.Id] != &Body || !noAlternateEntry(Func, Body) ||
        !Body.ExceptionalSuccs.empty() ||
        !llvm::is_contained(Body.Preds, Body.Id))
      continue;
    const int Next =
        Body.Succs.front() == Body.Id ? Body.Succs.back() : Body.Succs.front();
    const int Prev =
        Body.Preds.front() == Body.Id ? Body.Preds.back() : Body.Preds.front();
    if (!Valid(Next) || !Valid(Prev) || Next == Prev || Next == Body.Id ||
        Prev == Body.Id)
      continue;
    const auto &Before = Blocks[Prev];
    const auto &Exit = Blocks[Next];
    if (Before.Succs.size() != 1 || !Before.hasSucc(Body.Id) ||
        Before.EndAddr != Body.StartAddr || Exit.StartAddr != Body.EndAddr ||
        Exit.Preds.size() != 1 || Exit.Preds.front() != Body.Id ||
        !noAlternateEntry(Func, Exit) ||
        !llvm::any_of(Exit.Ops,
                      [](const LowOp &O) { return O.Opcode == NdOp::CALL; }))
      continue;
    const auto Trips = pushCount(Before, Body);
    if (!Trips || Body.Ops.size() > Remaining / *Trips ||
        AddressTaken(Body.StartAddr) || AddressTaken(Exit.StartAddr))
      continue;
    Remaining -= Body.Ops.size() * Trips.value();
    Loops.emplace(Body.Id, Loop{*Trips, Next});
  }
  if (Loops.empty())
    return;
  // The three expected edges above must also be the entire incoming
  // graph. A missing back-reference could otherwise bypass the initial
  // count or enter the call without having pushed the record.
  std::vector<size_t> Incoming(Blocks.size());
  for (const auto &B : Blocks) {
    for (int Id : B.Succs)
      if (Valid(Id))
        ++Incoming[Id];
    for (const auto &Edge : B.ExceptionalSuccs)
      if (Valid(Edge.BlockId))
        ++Incoming[Edge.BlockId];
  }
  std::erase_if(Loops, [&](const auto &Item) {
    const auto &[Id, Plan] = Item;
    return Incoming[Id] != Blocks[Id].Preds.size() ||
           Incoming[Plan.Exit] != Blocks[Plan.Exit].Preds.size();
  });
}

llvm::ArrayRef<LowOp>
X64ArgumentPushes::frameOps(const LowBlock &Block,
                            std::vector<LowOp> &Scratch) const {
  const auto It = Loops.find(Block.Id);
  if (It == Loops.end())
    return Block.Ops;
  Scratch.clear();
  for (unsigned I = 0; I < It->second.Count; ++I)
    llvm::append_range(Scratch, llvm::drop_end(Block.Ops));
  return Scratch;
}

void X64ArgumentPushes::expand(MedFunc &Func) const {
  for (const auto &[Id, Plan] : Loops) {
    auto &Header = Func.Blocks[Id];
    auto &Exit = Func.Blocks[Plan.Exit];
    if (Header.Ops.empty() || Header.Ops.back().Opcode != NdOp::COND_BR)
      throw LowToMedConversionError("counted argument push lost its branch");
    // No alternate edge reaches the call. Keep the setup in its block for
    // consumers which collect a call's operands in reverse order. A cloned
    // statement cannot stand for a unique original operation.
    Header.Ops.pop_back();
    for (auto &Op : Header.Ops)
      Op.OriginSeq = -1;
    std::vector<MedOp> Ops;
    Ops.reserve(Plan.Count * Header.Ops.size() + Exit.Ops.size());
    for (unsigned I = 0; I < Plan.Count; ++I)
      llvm::append_range(Ops, Header.Ops);
    for (auto &Op : Exit.Ops)
      Ops.push_back(std::move(Op));
    Exit.Ops = std::move(Ops);
    Header.Ops.clear();
    std::erase(Header.Succs, Id);
    std::erase(Header.Preds, Id);
  }
}

} // namespace neverd
