//===- Frame.cpp - Cell SPU source frames -------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Prove local-store frame bounds and private quadword transfers before
/// replacing a restore by its saved SSA value in source views.
///
//===----------------------------------------------------------------------===//

#include "Frame.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/intrinsics/SPU/LocalStore.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/SPU/Arguments.h"
#include "neverd/lift/SPU/SPUFrame.h"
#include "neverd/lift/SPU/SPURegisters.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::spu {
namespace {

using Functions = std::map<va_t, const LowFunc *>;

// Even a direct call can read the caller's back chain. Only cross one
// whose complete body uses neither memory nor a stack pointer.
bool independentLeaf(const MedOp &Call, const Functions *Callees,
                     size_t &Budget) {
  if (!Callees || Call.NumInputs != 1 || !Call.Inputs[0].isConst() ||
      Call.SourceCallHint || Call.DoesNotReturn)
    return false;
  auto Found = Callees->find(Call.Inputs[0].ConstVal);
  if (Found == Callees->end() || !Found->second)
    return false;
  const auto &Body = *Found->second;
  if (Body.Blocks.size() != 1 || !Body.hasCompleteLiftCoverage())
    return false;
  const auto &Ops = Body.Blocks.front().Ops;
  if (Ops.empty() || Ops.size() > Budget || Ops.back().Opcode != NdOp::RETURN)
    return false;
  Budget -= Ops.size();
  for (const auto &Op : Ops)
    if ((&Op != &Ops.back() && Op.Opcode == NdOp::RETURN) ||
        !independentOfCallerFrame(Op, &Ops.back()))
      return false;
  return true;
}

using Definitions = MedValueMap<const MedOp *>;

const MedOp *definition(const Definitions &Defs, const MedVar &V, NdOp Code) {
  if (V.Kind != MedVar::Temp)
    return nullptr;
  const auto *D = Defs.lookup(medValueKey(V));
  if (!D || D->Dead || D->Opcode != Code || D->Output.Size != V.Size ||
      D->NumInputs != 2 || D->MemoryOrdering != NdMemoryOrdering::None ||
      D->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !D->IntrinsicOutputs.empty())
    return nullptr;
  return D;
}

struct Access {
  MedOp *Op;
  int64_t Offset;
};

// Masking a stack address to local-store size is redundant within a
// proven frame. Truncating the corresponding host pointer would lose it.
std::optional<Access> frameAccess(MedOp &Op, const Definitions &Defs,
                                  EntryStackOffsetProof &Proof,
                                  int64_t FrameBytes) {
  const bool Load = Op.Opcode == NdOp::LOAD && Op.NumInputs == 1;
  const bool Store = Op.Opcode == NdOp::STORE && Op.NumInputs == 2;
  if ((!Load && !Store) || Op.Dead || Op.SourceObserved ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      !Op.IntrinsicOutputs.empty() ||
      (Load ? Op.Output.Size : Op.Inputs[1].Size) != kQuadwordBytes ||
      Op.Inputs[0].Size != kWordBytes)
    return std::nullopt;
  const auto *Mask = definition(Defs, Op.Inputs[0], NdOp::INT_AND);
  if (!Mask || Mask->Addr != Op.Addr || Mask->Inputs[0].Size != kWordBytes ||
      !Mask->Inputs[1].isConst() || Mask->Inputs[1].Size != kWordBytes ||
      Mask->Inputs[1].ConstVal != kQuadwordMask ||
      isAddressProvenance(Mask->Inputs[1].Provenance))
    return std::nullopt;
  const auto At = Proof.offset(Mask->Inputs[0]);
  if (!At || !inFrame(*At, FrameBytes))
    return std::nullopt;
  return Access{&Op, *At};
}

const MedVar *savedWord(const Definitions &Defs, const MedVar &Value,
                        unsigned Index) {
  const auto *Whole = definition(Defs, Value, NdOp::CONCAT);
  if (!Whole || Value.Size != kQuadwordBytes)
    return nullptr;
  const auto &Half = Whole->Inputs[Index / 2];
  const auto *Pair = definition(Defs, Half, NdOp::CONCAT);
  if (!Pair || Half.Size != kQuadwordBytes / 2 ||
      Pair->Inputs[Index % 2].Size != kWordBytes)
    return nullptr;
  return &Pair->Inputs[Index % 2];
}

bool linkSave(const MedFunc &Func, const Definitions &Defs,
              const MedVar &Value) {
  for (unsigned I = 0; I < kWordsPerRegister; ++I) {
    const auto *V = savedWord(Defs, Value, I);
    if (!V || V->Kind != MedVar::Reg || V->RegOff != word(kLinkRegister, I) ||
        !isEntryLiveInValue(Func, *V, V->RegOff))
      return false;
  }
  return true;
}

MedVar scalar(uint64_t Bits, uint16_t Size) {
  return MedVar::makeConst(Bits, Size, ConstantAddressProvenance::Scalar);
}

// Prove every memory access belongs to the same straight-line frame
// before forwarding a single word. A partial access, escaping frame
// address or an opaque call keeps the complete save and restore.
bool privateTransfers(const MedFunc &Func, const Definitions &Defs,
                      llvm::ArrayRef<Access> Accesses, const Functions *Callees,
                      MedValueMap<MedVar> &Reloads) {
  const auto &First = Func.Blocks.front();
  const auto &Last = Func.Blocks.back();
  if (Func.AnalystStackFrame || Func.ExceptionMetadata ||
      !First.isFunctionEntry(Func.Entry) || !First.Preds.empty() ||
      !Last.Succs.empty() || Last.Ops.empty() ||
      Last.Ops.back().Opcode != NdOp::RETURN)
    return false;
  // A returning call can end a block. Its sole continuation must be
  // entered only through that call, without a join or landing pad.
  const MedBlock *Prev = nullptr;
  for (const auto &B : Func.Blocks) {
    if (!B.Phis.empty() || !B.ExceptionalPreds.empty() ||
        !B.ExceptionalSuccs.empty() ||
        (Prev && (Prev->Succs.size() != 1 || Prev->Succs.front() != B.Id ||
                  B.Preds.size() != 1 || B.Preds.front() != Prev->Id)))
      return false;
    Prev = &B;
  }
  llvm::DenseMap<int64_t, MedVar> Slots;
  MedValueMap<bool> Derived;
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  for (const auto &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (!Budget || Op.SourceObserved ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !Op.IntrinsicOutputs.empty())
        return false;
      --Budget;
      if (Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::LOAD) {
        if (Accesses.empty() || Accesses.front().Op != &Op)
          return false;
        const int64_t At = Accesses.front().Offset;
        Accesses = Accesses.drop_front();
        if (Op.Opcode == NdOp::STORE) {
          const MedVar &Value = Op.Inputs[1];
          if (At >= 0 && (At != kQuadwordBytes || !linkSave(Func, Defs, Value)))
            return false;
          Slots[At] = Value;
        } else {
          auto It = Slots.find(At);
          if (It == Slots.end() || Op.Output.Kind != MedVar::Temp)
            return false;
          Reloads[medValueKey(Op.Output)] = It->second;
          if (Derived.lookup(medValueKey(It->second)))
            Derived[medValueKey(Op.Output)] = true;
        }
        continue;
      }
      if (Op.Opcode == NdOp::CALL) {
        if (!independentLeaf(Op, Callees, Budget))
          return false;
        continue;
      }
      if (!localFrameOperation(Op.Opcode) && &Op != &Last.Ops.back())
        return false;
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const MedVar &V = Op.Inputs[I];
        if (V.isConst() ||
            !((V.Kind == MedVar::Reg && V.RegOff == word(kStackRegister)) ||
              Derived.lookup(medValueKey(V))))
          continue;
        if (Op.Opcode == NdOp::RETURN ||
            (Op.Output.Kind == MedVar::Reg &&
             Op.Output.RegOff != word(kStackRegister)))
          return false;
        Derived[medValueKey(Op.Output)] = true;
      }
    }
  return Accesses.empty();
}

// Stage only words actually written on a path to the transfer. Give SSA
// their uses before it can discard a definition or prune a needed join.
// An earlier call ends the proof that unchanged entry words still reach us.
using BlockMap = llvm::DenseMap<int, const MedBlock *>;
void findPreparedWords(const MedBlock &At, size_t Before,
                       const BlockMap &Blocks, CallbackInputs &Inputs,
                       size_t &Budget) {
  llvm::DenseSet<int> Visited;
  llvm::SmallVector<std::pair<const MedBlock *, size_t>, 8> Work;
  Work.emplace_back(&At, Before);
  auto Charge = [&]() {
    if (!Budget)
      throw LowToMedConversionError("SPU call argument work budget exceeded");
    --Budget;
  };
  while (!Work.empty()) {
    auto [Block, End] = Work.pop_back_val();
    if (Block->isRuntimeEntry())
      throw LowToMedConversionError("unsupported SPU event entry");
    bool Stopped = false;
    while (End) {
      Charge();
      const auto &Op = Block->Ops[--End];
      if (Op.Dead)
        continue;
      const auto &V = Op.Output;
      if (V.Kind == MedVar::Reg && V.Size && V.RegOff >= word(kFirstArgument) &&
          V.RegOff < word(kLastArgument + 1)) {
        if (V.Size != kWordBytes || V.RegOff % kWordBytes)
          throw LowToMedConversionError("invalid SPU argument word");
        Inputs.Written.set((V.RegOff - word(kFirstArgument)) / kWordBytes);
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        Inputs.FromEntry = false;
        Stopped = true;
        break;
      }
    }
    if (Stopped)
      continue;
    for (int P : Block->Preds) {
      Charge();
      if (!Visited.insert(P).second)
        continue;
      const auto *Pred = Blocks.lookup(P);
      if (!Pred)
        throw LowToMedConversionError("missing SPU call predecessor");
      Work.emplace_back(Pred, Pred->Ops.size());
    }
  }
  const auto Count = Inputs.Written.count();
  if (Count > Budget)
    throw LowToMedConversionError("SPU call argument work budget exceeded");
  Budget -= Count;
}

} // namespace

// Capture the register uses before SSA can discard words that only
// the callee observes. A proven independent leaf needs no device frame.
void prepareFrameCalls(MedFunc &Func, const Functions *Callees, int &Next,
                       CallbackEntries &Callbacks,
                       llvm::function_ref<MedVar(const NdVar &)> Bind) {
  if (Func.AnalysisOnly || Func.SkippedSSA)
    return;
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  auto Call = [](const MedOp &Op) {
    return !Op.Dead && !Op.IsTailCall &&
           (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL);
  };
  // Scan the unmodified CFG. An event guard can separate a prepared
  // register and its use, even when they share a physical instruction.
  BlockMap Blocks;
  size_t ArgumentBudget = limits::ir::kSourceEntrySpillWork;
  for (const auto &B : Func.Blocks) {
    for (size_t I = 0; I < B.Ops.size(); ++I) {
      const auto &Op = B.Ops[I];
      if (Op.Dead || Op.Opcode != NdOp::INDIR_CALL)
        continue;
      if (Op.IsTailCall || Op.DoesNotReturn || Op.SourceCallHint ||
          !Op.CallSiteId || Op.NumInputs != 1 ||
          Op.Inputs[0].Size != kWordBytes || Op.Output.Kind != MedVar::Reg ||
          Op.Output.RegOff != word(kFirstArgument) ||
          Op.Output.Size != kWordBytes || !Op.IntrinsicOutputs.empty())
        throw LowToMedConversionError("unsupported SPU indirect call shape");
      if (Blocks.empty())
        for (const auto &Block : Func.Blocks)
          if (!Blocks.try_emplace(Block.Id, &Block).second)
            throw LowToMedConversionError("duplicate SPU block identity");
      auto [It, Added] = Callbacks.try_emplace(Op.CallSiteId);
      if (!Added)
        throw LowToMedConversionError("duplicate SPU indirect call");
      findPreparedWords(B, I, Blocks, It->second, ArgumentBudget);
    }
  }
  auto Temp = [&](uint16_t Size) {
    if (Next == std::numeric_limits<int>::max())
      throw LowToMedConversionError("SPU call frame identity overflow");
    MedVar V;
    V.Id = Next++;
    V.Size = Size;
    V.TheArch = Arch::SPU;
    return V;
  };
  for (auto &B : Func.Blocks) {
    if (llvm::none_of(B.Ops, Call))
      continue;
    std::vector<MedOp> Result;
    Result.reserve(B.Ops.size());
    for (auto &Op : B.Ops) {
      if (!Call(Op) ||
          (Op.Opcode == NdOp::CALL && independentLeaf(Op, Callees, Budget))) {
        Result.push_back(std::move(Op));
        continue;
      }
      const auto Address = Op.Addr;
      if (!validPC(Address))
        throw LowToMedConversionError("invalid SPU call address");
      const bool Returns = !Op.DoesNotReturn;
      enterFrame(Result, Address, Bind, Temp, scalar);
      if (Op.Opcode == NdOp::INDIR_CALL) {
        const auto &Written = Callbacks.at(Op.CallSiteId).Written;
        for (unsigned I = 0; I < kArgumentWords; ++I) {
          if (!Written.test(I))
            continue;
          const auto V = Bind(
              NdVar::reg(word(kFirstArgument) + I * kWordBytes, kWordBytes));
          stageCallWord(Result, Address, I, V, scalar);
        }
      }
      Result.push_back(std::move(Op));
      if (Returns)
        leaveFrame(Result, Address, scalar);
    }
    B.Ops = std::move(Result);
  }
}

// Keep the physical call for SSA and register discovery. Its target
// is a local-store PC, never a native function pointer. After recovery
// bind unchanged parameter words in addition to explicit preparations.
// Words absent from this source interface belong to the device context.
bool dispatchCallbacks(MedFunc &Func, const CallbackEntries &Callbacks) {
  if (Func.AnalysisOnly)
    return false;
  size_t Budget = limits::ir::kSourceEntrySpillWork;
  bool Changed = false;
  for (auto &B : Func.Blocks) {
    if (llvm::none_of(B.Ops, [](const MedOp &Op) {
          return !Op.Dead && Op.Opcode == NdOp::INDIR_CALL;
        }))
      continue;
    std::vector<MedOp> Result;
    Result.reserve(B.Ops.size());
    for (auto &Op : B.Ops) {
      if (!Op.Dead && Op.Opcode == NdOp::INDIR_CALL) {
        const auto It = Callbacks.find(Op.CallSiteId);
        if (It == Callbacks.end() || !validPC(Op.Addr) || Op.IsTailCall ||
            Op.DoesNotReturn || Op.SourceCallHint ||
            !Op.IntrinsicOutputs.empty() || Op.Output.TheArch != Arch::SPU ||
            !projectCallback(
                Op, [](const MedVar &V) { return V.ConstVal; }, scalar))
          throw LowToMedConversionError("unavailable SPU callback state");
        if (It->second.FromEntry) {
          for (const auto &P : Func.Params) {
            if (P.RegOff < word(kFirstArgument) ||
                P.RegOff >= word(kLastArgument + 1) ||
                P.RegOff % kQuadwordBytes || P.Size != kWordBytes)
              throw LowToMedConversionError("invalid SPU callback parameter");
            const unsigned I =
                (P.RegOff - word(kFirstArgument)) / kQuadwordBytes;
            const auto Index = I * kWordsPerRegister;
            if (!It->second.Written.test(Index)) {
              if (!Budget)
                throw LowToMedConversionError(
                    "SPU call argument work budget exceeded");
              --Budget;
              stageCallWord(Result, Op.Addr, Index, P, scalar);
            }
          }
        }
        Changed = true;
      }
      Result.push_back(std::move(Op));
    }
    B.Ops = std::move(Result);
  }
  return Changed;
}

bool projectMemory(MedFunc &Func, const Functions *Callees) {
  if (Func.SkippedSSA || Func.AnalysisOnly || Func.Blocks.empty())
    return false;
  Definitions Defs;
  for (const auto &B : Func.Blocks)
    for (const auto &Op : B.Ops)
      if (Op.Output.Kind == MedVar::Temp && Op.Output.Size &&
          !Defs.try_emplace(medValueKey(Op.Output), &Op).second)
        return false;
  llvm::SmallVector<Access, 8> Accesses;
  llvm::SmallVector<MedOp *> Local;
  {
    EntryStackOffsetProof Proof(Func, Arch::SPU, BinaryFormat::ELF,
                                Func.EntryKind);
    for (auto &B : Func.Blocks)
      for (auto &Op : B.Ops) {
        if (Op.Dead || (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE))
          continue;
        if (auto A = frameAccess(Op, Defs, Proof, Func.FrameSize))
          Accesses.push_back(*A);
        else
          Local.push_back(&Op);
      }
  }
  if (Local.empty() && Accesses.empty())
    return bindLocalRegisters(Func);
  // An unproved spill, an incoming slot, or a callee can observe the
  // same storage as a computed address. Keep all transfers on the device
  // unless every reload is accounted for in the private frame.
  MedValueMap<MedVar> Reloads;
  if (!Local.empty() ||
      !privateTransfers(Func, Defs, Accesses, Callees, Reloads)) {
    for (const auto &A : Accesses)
      Local.push_back(A.Op);
    for (auto *Op : Local) {
      if (!Op->IntrinsicOutputs.empty() ||
          !projectLocalAccess(
              *Op, [](const MedVar &V) { return V.ConstVal; }, scalar))
        throw LowToMedConversionError("invalid SPU quadword transfer");
    }
    bindLocalRegisters(Func);
    return true;
  }
  for (const Access &A : Accesses) {
    auto &Op = *A.Op;
    if (Op.Opcode == NdOp::LOAD) {
      Op.Opcode = NdOp::COPY;
      Op.Inputs[0] = Reloads.lookup(medValueKey(Op.Output));
    }
  }
  for (auto &B : Func.Blocks)
    for (auto &Op : B.Ops) {
      if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 ||
          Op.Output.Size != kWordBytes || !Op.Inputs[1].isConst() ||
          Op.Inputs[0].Kind != MedVar::Temp)
        continue;
      const uint64_t At = Op.Inputs[1].ConstVal;
      const auto It = Reloads.find(medValueKey(Op.Inputs[0]));
      if (It == Reloads.end() || At >= kQuadwordBytes || At % kWordBytes)
        continue;
      if (const auto *V = savedWord(Defs, It->second,
                                    kWordsPerRegister - 1 - At / kWordBytes)) {
        Op.Opcode = NdOp::COPY;
        Op.NumInputs = 1;
        Op.Inputs[0] = *V;
      }
    }
  // The complete access proof applies to every store. Remove them only
  // after resolving all uses of the definitions in these blocks.
  for (auto &B : Func.Blocks)
    std::erase_if(B.Ops,
                  [](const MedOp &Op) { return Op.Opcode == NdOp::STORE; });
  // Forwarding a saved link can expose its original words as data.
  // Compute entry demand only after removing the private transfers.
  bindLocalRegisters(Func);
  return true;
}

} // namespace neverd::spu
