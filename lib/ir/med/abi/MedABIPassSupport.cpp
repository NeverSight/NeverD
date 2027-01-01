//===- MedABIPassSupport.cpp - ABI-recovery slicing helpers ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Data-flow and stack-offset tracing helpers backing the per-call-site
/// argument scans in recoverCallAbi (MedABIPass.cpp): indirect-target
/// resolution, stack-pointer offset tracing, and cross-block argument-register
/// recovery.  See MedABIPassDetail.h for the shared declarations.
///
//===----------------------------------------------------------------------===//

#include "../../../safety/StackSlotFlow.h"
#include "../../CallbackReturnPath.h"
#include "../X86/I386RegisterSetup.h"
#include "../pass/MedEntryStackOffsets.h"
#include "MedABIPassDetail.h"
#include "MedStackDeltaCache.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedGoResults.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

bool isAbiRecoveryBarrier(const MedOp &Op, bool RegistersOnly) {
  return endsCallArgumentSetup(Op, RegistersOnly);
}

/// A call ends argument setup for a register it may change. A direct callee
/// that provably never writes that register leaves the incoming value in
/// place, so the call is not a barrier for that one argument.
static bool callKeepsArgumentRegister(const AbiCallContext &C, const MedOp &Op,
                                      int ArgIndex) {
  if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
    return false;
  if (ArgIndex < 0 || ArgIndex >= static_cast<int>(C.Layout.Registers.size()))
    return false;
  const auto Writes = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.Size != 0 &&
           C.Layout.registerIndex(Value.RegOff) == ArgIndex;
  };
  if (Writes(Op.Output) || llvm::any_of(Op.IntrinsicOutputs, Writes))
    return false;
  if (Op.PreservesCallerSaved)
    return true;
  const uint64_t Reg = C.Layout.Registers[static_cast<size_t>(ArgIndex)];
  return callPreservesRegisterBytes(C.TheArch, Op.CallPreservedGPRs, Reg,
                                    C.Layout.SlotBytes);
}

namespace {
/// The indirect call takes the entry registers. Its target comes from
/// one of them or from a parameter through loads, constant offsets
/// and copies. A subsequent direct call may take its result.
bool forwardsThroughArgument(const MedFunc &Func, const BinaryImage &Img,
                             const IntegerArgumentLayout &Layout) {
  if (Func.SourceTypeHint || Func.ExactRegisterParameters)
    return false;
  using Key = std::tuple<int, int, int>;
  const auto KeyOf = [](const MedVar &V) {
    return Key{static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  const auto IsArgument = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && Layout.registerIndex(V.RegOff) >= 0;
  };
  // Where the function defines each value, and its one indirect call.
  std::map<Key, const MedOp *> Defs;
  const MedOp *Call = nullptr;
  bool GuardedReturn = false;
  for (const MedBlock &Block : Func.Blocks) {
    bool Returning = GuardedReturn;
    if (Returning && Block.isRuntimeEntry())
      return false;
    // The common exit can also join the scratch register's two
    // versions. This definition is downstream of the callback.
    if (!GuardedReturn && llvm::any_of(Block.Phis, [&](const auto &Phi) {
          return IsArgument(Phi.Output);
        }))
      return false;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::CALL)
        return false;
      if (Op.Opcode == NdOp::INDIR_CALL) {
        // The call-register solve has checked the return sequence in
        // LowIR. SSA may express an integer result adjustment through
        // temporaries. Check that the same call still leads to the return.
        if (Call || Op.NumInputs < 1)
          return false;
        const MedOp &Last = Block.Ops.back();
        if (Last.Opcode != NdOp::RETURN) {
          if (Last.Opcode != NdOp::COND_BR || Last.NumInputs != 2)
            return false;
          const MedBlockIdIndex Blocks(Func);
          if (!Blocks.unique() || !detail::callbackReturnPath(
                                      Block, Last.Inputs[0].ConstVal,
                                      [&](int Id) { return Blocks.first(Id); }))
            return false;
        }
        Call = &Op;
        // A copy to RCX for the next call is not a definition of an
        // incoming argument of this one. Check both calls and the copy
        // before skipping over the result's use.
        const size_t Next = I + 2;
        Returning = !Block.isRuntimeEntry() && !Op.IsTailCall &&
                    detail::wholeWin64CallbackReturn(Img, Func.Blocks, Block);
        if (Returning && Last.Opcode == NdOp::COND_BR) {
          // The entry is first. Both remaining blocks follow the call,
          // in either storage order, with no independent entry.
          if (!Block.isFunctionEntry(Func.Entry) ||
              llvm::any_of(Func.ModuleAnalysisRoots,
                           [&](va_t Root) { return Root != Func.Entry; }))
            return false;
          GuardedReturn = true;
          continue;
        }
        if (Returning &&
            detail::callsWithCallbackResult(
                Img, Block, Next,
                [](const MedVar &V, uint64_t Reg, unsigned Size) {
                  return V.Kind == MedVar::Reg && V.RegOff == Reg &&
                         V.Size == Size;
                },
                [](const MedVar &V) { return V.ConstVal; },
                /*MayBindResult=*/true) &&
            !Block.Ops[Next].IsTailCall)
          I = Next;
        continue;
      }
      // LowIR checked the return sequence. A temporary in an argument
      // register after the call supplies neither its target nor its inputs.
      // Still reject additional calls above.
      if (Returning)
        continue;
      // Only the entry's copy of an argument register to itself.
      if (IsArgument(Op.Output) &&
          !(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            IsArgument(Op.Inputs[0]) &&
            Op.Inputs[0].RegOff == Op.Output.RegOff))
        return false;
      if (Op.Output.Id >= 0)
        Defs[KeyOf(Op.Output)] = &Op;
    }
  }
  if (!Call)
    return false;
  // The target back through loads, constant offsets and copies to the
  // argument register it comes from, which still holds the value the
  // function was entered with, or to a parameter the stack passes; each
  // definition is taken at most once.
  MedVar Value = Call->Inputs[0];
  for (size_t Steps = Defs.size();
       !IsArgument(Value) && Value.Kind != MedVar::Param; --Steps) {
    const auto Def = Defs.find(KeyOf(Value));
    if (!Steps || Value.isConst() || Def == Defs.end())
      return false;
    const MedOp &Op = *Def->second;
    if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::COPY) &&
        Op.NumInputs >= 1)
      Value = Op.Inputs[0];
    else if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
             Op.Inputs[1].isConst())
      Value = Op.Inputs[0];
    else if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
             Op.Inputs[0].isConst())
      Value = Op.Inputs[1];
    else
      return false;
  }
  return true;
}
} // namespace

// Visit full predecessor blocks, except for the first visit to the use.
// A PHI limits only that first step to the edges carrying the entry value.
static bool
incomingArgumentReaches(const MedFunc &Func, const MedBlock &Use,
                        size_t UseIndex, size_t &Remaining, const auto &Lookup,
                        const auto &Clobbers,
                        const safety::detail::ExactPhiGraph *Graph = nullptr,
                        const std::set<int> *Incoming = nullptr) {
  std::vector<std::pair<const MedBlock *, size_t>> Work{{&Use, UseIndex}};
  std::set<int> Seen;
  bool ReachedEntry = false;
  while (!Work.empty()) {
    auto [B, End] = Work.back();
    Work.pop_back();
    if (!Remaining || End > B->Ops.size() || !B->ExceptionalPreds.empty())
      return false;
    --Remaining;
    // Revisit the call block on a backedge: the entire previous iteration,
    // including its calls, must preserve the incoming value as well.
    if (End == B->Ops.size() && !Seen.insert(B->Id).second)
      continue;
    if (Graph && (B->isRuntimeEntry() || B->Preds.size() > Remaining ||
                  !Graph->hasCompleteNormalPredecessors(*B)))
      return false;
    auto Root = Func.ModuleAnalysisRoots.lower_bound(B->StartAddr);
    if (Root != Func.ModuleAnalysisRoots.end() &&
        (*Root == B->StartAddr || *Root < B->EndAddr) && *Root != Func.Entry)
      return false;
    for (size_t I = 0; I < End; ++I) {
      if (!Remaining)
        return false;
      --Remaining;
      if (Clobbers(B->Ops[I]))
        return false;
    }
    if (B == &Func.Blocks.front()) {
      ReachedEntry = true;
      if (B->Preds.empty())
        continue;
    } else if (B->Preds.empty())
      return false;
    for (int Id : B->Preds) {
      if (Incoming && B == &Use && End == UseIndex && !Incoming->contains(Id))
        continue;
      const MedBlock *P = Lookup(Id);
      if (!P ||
          (!Graph && std::count(P->Succs.begin(), P->Succs.end(), B->Id) != 1))
        return false;
      Work.emplace_back(P, P->Ops.size());
    }
  }
  return ReachedEntry;
}

bool incomingArgumentReachesCall(const AbiCallContext &C, int ArgIndex,
                                 bool CallsKeep) {
  if (C.Func.Blocks.empty() || C.CallIdx < 0)
    return false;
  size_t Remaining = limits::kMaxCallSetupStackProofWork;
  std::optional<MedBlockIdIndex> OwnBlocks;
  const MedBlockIdIndex &Blocks =
      C.Blocks ? *C.Blocks : OwnBlocks.emplace(C.Func);
  if (!Blocks.unique())
    return false;
  const auto Clobbers = [&](const MedOp &Op) {
    if (endsCallArgumentSetup(Op, /*RegistersOnly=*/true) &&
        !(CallsKeep && callKeepsArgumentRegister(C, Op, ArgIndex)) &&
        !(CallsKeep && C.TheArch == Arch::X86 && !C.CI.IsIndirect &&
          static_cast<unsigned>(ArgIndex) < C.Layout.Registers.size() &&
          i386KeepsSetup(Op, C.Layout.Registers[ArgIndex])))
      return true;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
        C.Layout.registerIndex(Op.Output.RegOff) == ArgIndex &&
        !(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0] == Op.Output))
      return true;
    return false;
  };
  return incomingArgumentReaches(
      C.Func, C.Blk, C.CallIdx, Remaining,
      [&](int Id) { return Blocks.first(Id); }, Clobbers);
}

bool incomingArgumentOnPhiEdge(const MedFunc &Func, const MedBlock &Block,
                               const PhiNode &Phi,
                               const safety::detail::ExactPhiGraph &Graph,
                               size_t &Remaining, size_t BeforeOp) {
  const auto &V = Phi.Output;
  if (Func.SkippedSSA || !Func.CompleteLiftCoverage || Func.Blocks.empty() ||
      !Func.Blocks.front().Preds.empty() ||
      Graph.blockById(Block.Id) != &Block ||
      !Func.Blocks.front().isFunctionEntry(Func.Entry) ||
      &Block == &Func.Blocks.front() || Block.isRuntimeEntry() ||
      Phi.ExceptionalEntry || V.Kind != MedVar::Reg || V.Id < 0 ||
      V.SSAVer < 0 || !V.Size || Phi.Args.size() > Remaining ||
      !Graph.hasCompleteIncoming(&Block - Func.Blocks.data(), Phi))
    return false;
  Remaining -= Phi.Args.size();
  // The renamer uses version -1 only if no definition or alias displaced
  // the original register. Do not reinterpret an unspecified clobber.
  auto Entry = V;
  Entry.SSAVer = -1;
  std::set<int> Incoming;
  for (const auto &[Pred, Arg] : Phi.Args) {
    if (Arg.Kind != MedVar::Reg || Arg.SSAVer >= 0)
      continue;
    if (!safety::detail::sameRegisterOccurrence(Entry, Arg))
      return false;
    Incoming.insert(Pred);
  }
  if (Incoming.empty())
    return false;
  const auto Overlaps = [&](const MedVar &Out) {
    if (Out.Kind != MedVar::Reg)
      return false;
    if (!Out.Size)
      return Out.RegOff == V.RegOff;
    return Out.RegOff <= V.RegOff ? V.RegOff - Out.RegOff < Out.Size
                                  : Out.RegOff - V.RegOff < V.Size;
  };
  return incomingArgumentReaches(
      Func, Block, BeforeOp, Remaining,
      [&](int Id) { return Graph.blockById(Id); },
      [&](const MedOp &Op) {
        return endsCallArgumentSetup(Op, /*RegistersOnly=*/true) ||
               Overlaps(Op.Output) ||
               llvm::any_of(Op.IntrinsicOutputs, Overlaps);
      },
      &Graph, &Incoming);
}

bool forwardsIndirectly(const MedFunc &Func, const BinaryImage &Img) {
  const BinaryFormat Format = Img.abiFormat();
  if (!Func.ForwardsArguments || Img.Arch != Arch::X64 ||
      (Format != BinaryFormat::ELF && Format != BinaryFormat::COFF) ||
      Img.ExceptionMetadata.GoModule)
    return false;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  return forwardsThroughArgument(Func, Img,
                                 TRI.integerArgumentLayout(Format)) &&
         !Img.findImportAt(Func.Entry);
}

/// Win32 can push the outer arguments, look up stdout or stderr, pop its
/// index, then push the returned stream over that same word. The CRT getter
/// receives no pointer into the caller's argument area. Require both stores
/// at the final call SP and verify the owner of the resolved import.
static bool reusesWin32StreamSlot(const AbiCallContext &C,
                                  const BinaryImage &Image, size_t Index,
                                  const CallSetupStackValue &Stream) {
  const auto &Op = C.Blk.Ops[Index];
  if (Index == 0 || Op.Opcode != NdOp::INDIR_CALL || Op.IsTailCall ||
      Op.SourceCallHint || Op.NumInputs != 1 || !Op.Inputs[0].isConst() ||
      C.Func.CallInfos.empty() || C.Func.SkippedSSA ||
      C.Layout.CallStackBase != 0 || C.Layout.SlotBytes != C.TRI.PointerSize ||
      Image.Arch != Arch::X86 || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits32)
    return false;
  const auto &Call = C.Func.CallInfos.back();
  const auto *Value = std::get_if<MedVar>(&Stream);
  if (!Value || Value->Size != C.TRI.PointerSize || *Value != Op.Output ||
      Op.Output.Size != C.TRI.PointerSize || Op.Output.Id < 0 ||
      (Op.Output.Kind != MedVar::Reg && Op.Output.Kind != MedVar::Temp) ||
      Call.BlockId != C.Blk.Id || Call.OpIdx != static_cast<int>(Index) ||
      !Call.IsIndirect || Call.SourceCallHint ||
      Call.TargetAddr != Op.Inputs[0].ConstVal || Call.Args.size() != 1 ||
      !Call.Args.front().isConst() ||
      (Call.Args.front().ConstVal != 1 && Call.Args.front().ConstVal != 2) ||
      Call.Args.front().Size != C.TRI.PointerSize)
    return false;
  const auto *Import = Image.findImportAt(Call.TargetAddr);
  if (!Import || Import->IATAddr != Call.TargetAddr || Import->IsDelayImport ||
      !coff_loader::isUCRTStdioProvider(Import->Module) ||
      Import->Name != "__acrt_iob_func" ||
      Image.hasBytePatchIn(Call.TargetAddr, C.TRI.PointerSize))
    return false;
  const auto &Push = C.Blk.Ops[Index - 1];
  return Push.Opcode == NdOp::STORE && Push.NumInputs == 2 &&
         Push.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Push.MemoryOrdering == NdMemoryOrdering::None &&
         Push.Inputs[1].isConst() &&
         Push.Inputs[1].ConstVal == Call.Args.front().ConstVal &&
         Push.Inputs[1].Size == C.TRI.PointerSize &&
         C.CallStackOffset(Push.Inputs[0]) == 0;
}

bool mayBeMadeFromStackPointer(const MedVar &V, const TargetRegInfo &TRI,
                               MedDefSiteIndex &Definitions) {
  std::vector<MedVar> Pending{V};
  std::set<std::tuple<int, int, int, uint64_t>> Seen;
  while (!Pending.empty()) {
    const MedVar Cur = Pending.back();
    Pending.pop_back();
    if (Cur.isConst() || !Seen.emplace(static_cast<int>(Cur.Kind), Cur.Id,
                                       Cur.SSAVer, Cur.RegOff)
                              .second)
      continue;
    if (Seen.size() > limits::kCallArgStoreAddressDepth ||
        (Cur.Kind == MedVar::Reg && TRI.isStackPointer(Cur.RegOff)))
      return true;
    const MedDefSite Site = Definitions.find(Cur);
    if (Site.Ambiguous)
      return true;
    if (Site.Phi)
      for (const auto &[Pred, Arg] : Site.Phi->Args)
        Pending.push_back(Arg);
    if (Site.Op && Site.Op->Opcode != NdOp::LOAD &&
        Site.Op->Opcode != NdOp::CALL && Site.Op->Opcode != NdOp::INDIR_CALL)
      for (uint8_t I = 0; I < Site.Op->NumInputs; ++I)
        Pending.push_back(Site.Op->Inputs[I]);
  }
  return false;
}

// The Win32 stack and a mapped image occupy separate storage. Only a
// complete ordinary write with image provenance can cross the setup scan.
bool storesWin32DataObject(const BinaryImage &Image, const MedOp &Op) {
  if (Image.Arch != Arch::X86 || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits32 || Op.Opcode != NdOp::STORE ||
      Op.NumInputs != 2 || Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const MedVar &Address = Op.Inputs[0];
  const uint16_t Bytes = Op.Inputs[1].Size;
  if (!Address.isConst() || !isDataAddressProvenance(Address.Provenance) ||
      !Bytes || Address.ConstVal > UINT32_MAX - (Bytes - 1u))
    return false;
  const Segment *Seg = Image.getSegmentFor(Address.ConstVal);
  return Seg && Seg->isReadable() && Seg->isWritable() &&
         !Seg->isExecutable() && !Seg->ReadOnlyAfterRelocations &&
         Seg->contains(Address.ConstVal + Bytes - 1);
}

/// Two arms can prepare different-length argument lists for the same
/// variadic call. Require a separate value of the first named parameter
/// from each arm. Its value need not say how many arguments follow.
static bool separateVariadicLists(const AbiCallContext &C) {
  const auto &B = C.Blk;
  if (B.Preds.size() != 2 || !B.ExceptionalPreds.empty() ||
      !B.ExceptionalSuccs.empty() || B.Preds[0] == B.Preds[1] ||
      B.isFunctionEntry(C.Func.Entry) || !C.Blocks || !C.Blocks->unique() ||
      C.Layout.Registers.empty() ||
      B.Phis.size() > limits::kMaxCallSetupStackProofWork)
    return false;
  for (int Id : B.Preds) {
    const auto *Pred = C.Blocks->first(Id);
    if (!Pred || Pred->Succs.size() != 1 || Pred->Succs.front() != B.Id ||
        !Pred->ExceptionalPreds.empty() || !Pred->ExceptionalSuccs.empty())
      return false;
  }
  return llvm::any_of(B.Phis, [&](const PhiNode &Phi) {
    if (Phi.Output.Kind != MedVar::Reg ||
        Phi.Output.RegOff != C.Layout.Registers.front() ||
        Phi.ExceptionalEntry || Phi.Args.size() != B.Preds.size())
      return false;
    const auto &[LeftPred, Left] = Phi.Args[0];
    const auto &[RightPred, Right] = Phi.Args[1];
    return LeftPred != RightPred && llvm::is_contained(B.Preds, LeftPred) &&
           llvm::is_contained(B.Preds, RightPred) &&
           Left.Kind != MedVar::Unspecified &&
           Right.Kind != MedVar::Unspecified && Left != Right;
  });
}

/// Between the join and the call, allow the address of a stack word
/// and writes to later argument registers. A new value of the first
/// register would hide the distinction between the two lists.
static bool preparesVariadicArgument(const AbiCallContext &C, const MedOp &Op) {
  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  if (Op.Output.Kind == MedVar::Temp)
    return Op.Output.Size == C.Layout.SlotBytes && Op.NumInputs == 2 &&
           (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
           Op.Inputs[0].Size == Op.Output.Size && Op.Inputs[1].isConst() &&
           Op.Inputs[1].Size == Op.Output.Size &&
           !isAddressProvenance(Op.Inputs[1].Provenance);
  if (Op.Output.Kind != MedVar::Reg ||
      C.Layout.registerIndex(Op.Output.RegOff) <= 0 || Op.NumInputs != 1 ||
      !Op.Inputs[0].Size || Op.Inputs[0].Kind == MedVar::Unspecified ||
      (Op.Output.Size != sizeof(uint32_t) &&
       Op.Output.Size != C.Layout.SlotBytes))
    return false;
  return (Op.Opcode == NdOp::COPY && Op.Inputs[0].Size == Op.Output.Size) ||
         (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0].Size < Op.Output.Size);
}

std::map<int64_t, MedVar>
callSetupStackStores(const AbiCallContext &C, CallSetupStackJoins *Joins,
                     size_t *SharedWork, bool *Incomplete,
                     std::map<int64_t, CallSetupStackLane> *WideSlots,
                     const BinaryImage *FrameImage, bool *ReusedStreamSlot,
                     bool JoinVariadicWords) {
  if (ReusedStreamSlot)
    *ReusedStreamSlot = false;
  struct StoredWord {
    CallSetupStackValue Value;
    const MedOp *Origin = nullptr;
    bool Patched = false;
  };
  using Stores = std::map<int64_t, StoredWord>;
  const auto FullStore = [&](const MedOp *Store) {
    return Store && !Store->Output.Size &&
           Store->Inputs[1].Size == C.Layout.SlotBytes &&
           Store->Inputs[1].Kind != MedVar::Unspecified &&
           !holdsUndefinedIncomingScratch(C.Func, C.TheArch, C.Format,
                                          Store->Inputs[1]);
  };
  if (Joins)
    *Joins = {};
  const bool VariableLists =
      JoinVariadicWords && Joins && !Incomplete && separateVariadicLists(C);
  bool Partial = false;
  if (VariableLists)
    Incomplete = &Partial;
  if (Incomplete)
    *Incomplete = false;
  if (WideSlots)
    WideSlots->clear();
  const auto markIncomplete = [&] {
    if (Incomplete)
      *Incomplete = true;
  };
  const int64_t Word = C.Layout.SlotBytes;
  const int64_t Base = C.Layout.CallStackBase;
  if (Word <= 0 || C.MaxArgs <= 0 || Base < 0) {
    markIncomplete();
    return {};
  }
  const int64_t Limit = Base + Word * C.MaxArgs;
  const size_t SlotCount = static_cast<size_t>(C.MaxArgs);
  // A per-call bound also limits path duplication in diamonds. Exhaustion
  // publishes no partial predecessor proof.
  size_t Remaining = limits::kMaxCallSetupStackProofWork;
  if (SharedWork)
    Remaining = std::min(Remaining, *SharedWork);
  const size_t InitialWork = Remaining;
  llvm::scope_exit Charge([&] {
    if (SharedWork)
      *SharedWork -= InitialWork - Remaining;
  });
  std::optional<MedBlockIdIndex> OwnBlocks;
  const MedBlockIdIndex &Blocks =
      C.Blocks ? *C.Blocks : OwnBlocks.emplace(C.Func);
  if (!Blocks.unique()) {
    markIncomplete();
    return {};
  }
  using Arms =
      std::map<int64_t, std::vector<std::pair<int, CallSetupStackValue>>>;
  // A shorter call receives the same trailing padding as it would at
  // a separate call site (finalizeVariadicCallees). A gap or partial
  // store anywhere in either list prevents this proof.
  const auto PadShorter = [&](const Stores &Prefix, const Stores &First,
                              Stores &Second, Arms &Inputs) {
    // The join can supply the same leading words to both calls. Count
    // those words once. Neither arm may leave a gap or overlap them.
    const auto Full = [&](const Stores &List, int64_t Next) {
      for (const auto &[Offset, Value] : List) {
        const auto *V = std::get_if<MedVar>(&Value.Value);
        if (Offset != Next || !V || V->Size != Word ||
            V->Kind == MedVar::Unspecified)
          return false;
        Next += Word;
      }
      return true;
    };
    const int64_t Start = Base + int64_t(Prefix.size()) * Word;
    if (First.size() == Second.size() ||
        (Prefix.empty() && (First.empty() || Second.empty())) ||
        !Full(Prefix, Base) || !Full(First, Start) || !Full(Second, Start))
      return;
    const size_t Longer = std::max(First.size(), Second.size());
    const size_t Shorter = std::min(First.size(), Second.size());
    if (Longer - Shorter >= Remaining)
      return;
    Remaining -= Longer - Shorter;
    const auto Padding = MedVar::makeConst(0, C.Layout.SlotBytes,
                                           ConstantAddressProvenance::Scalar);
    for (size_t K = Shorter; K < Longer; ++K) {
      const int64_t Offset = Start + int64_t(K) * Word;
      if (K >= First.size())
        Inputs[Offset].emplace_back(C.Blk.Preds.front(), Padding);
      else
        Second.emplace(Offset, StoredWord{Padding});
    }
  };
  std::set<int> Active;
  const auto bytes = [&](const CallSetupStackValue &Value) {
    if (const auto *Scalar = std::get_if<MedVar>(&Value))
      return Scalar->Size;
    return Joins->Nodes[std::get<size_t>(Value)].Bytes;
  };
  auto same = [](const CallSetupStackValue &Left,
                 const CallSetupStackValue &Right) {
    if (Left.index() != Right.index())
      return false;
    if (const auto *Node = std::get_if<size_t>(&Left))
      return *Node == std::get<size_t>(Right);
    const auto &A = std::get<MedVar>(Left), &B = std::get<MedVar>(Right);
    return A.Kind == B.Kind && A.Id == B.Id && A.SSAVer == B.SSAVer &&
           A.Size == B.Size && A.RegOff == B.RegOff && A.TheArch == B.TheArch &&
           A.Provenance == B.Provenance &&
           A.AddressOwnerVA == B.AddressOwnerVA && A.RenameTag == B.RenameTag;
  };
  // At a split x86 call, each direct predecessor's final SP is the
  // incoming value of the same PHI. Earlier calls or a loop can obscure
  // the absolute depth. Use this equivalence only on that edge, never
  // as a global SP relation. The join below still needs every path.
  const auto IsSP = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == C.TRI.StackPointer &&
           V.Size == Word;
  };
  llvm::SmallDenseMap<int, const MedVar *, 4> EdgeSP;
  int64_t JoinOffset = 0;
  if (Joins &&
      (C.TheArch == Arch::X86 || (C.TheArch == Arch::X64 && Base == 0)) &&
      C.Blk.Preds.size() > 1 && C.Blk.ExceptionalPreds.empty()) {
    for (const auto &Phi : C.Blk.Phis) {
      if (!IsSP(Phi.Output))
        continue;
      if (Phi.ExceptionalEntry || Phi.Args.size() != C.Blk.Preds.size() ||
          Phi.Args.size() > Remaining)
        break;
      const auto Offset = C.CallStackOffset(Phi.Output);
      if (!Offset || *Offset < Base || *Offset >= Limit ||
          (*Offset - Base) % Word)
        break;
      JoinOffset = *Offset;
      Remaining -= Phi.Args.size();
      for (const auto &[Pred, V] : Phi.Args)
        if (!IsSP(V) || !EdgeSP.try_emplace(Pred, &V).second) {
          EdgeSP.clear();
          break;
        }
      if (llvm::any_of(C.Blk.Preds,
                       [&](int Pred) { return !EdgeSP.contains(Pred); }))
        EdgeSP.clear();
      break;
    }
  }
  std::function<Stores(const MedBlock &, size_t, unsigned)> Visit =
      [&](const MedBlock &B, size_t End, unsigned Depth) -> Stores {
    // The normal entry root reaches a split loop header through its preheader.
    const auto &Roots = C.Func.ModuleAnalysisRoots;
    const auto Root = B.Role == MedBlockRole::EntryLoopHeader
                          ? Roots.upper_bound(B.StartAddr)
                          : Roots.lower_bound(B.StartAddr);
    const bool Independent = B.Role != MedBlockRole::PredicatedEffect &&
                             Root != Roots.end() &&
                             (*Root == B.StartAddr || *Root < B.EndAddr);
    // A root inside an unsplit block could bypass any earlier local store.
    if (Independent && *Root != B.StartAddr) {
      markIncomplete();
      return {};
    }
    if (!Remaining || End > B.Ops.size() ||
        Depth >= limits::kCallArgStoreAddressDepth ||
        !Active.insert(B.Id).second) {
      markIncomplete();
      return {};
    }
    --Remaining;
    Stores Local;
    std::set<int64_t> Overwritten;
    std::map<int64_t, CallSetupStackReload> Patched;
    bool Inherit = true;
    const MedVar *Cursor = Depth == 1 ? EdgeSP.lookup(B.Id) : nullptr;
    int64_t CursorOffset = JoinOffset;
    for (size_t I = End; I > 0; --I) {
      // Every slot already has its closest store on this path, so no earlier
      // operation, predecessor or cycle reaches the call through it.
      if (Overwritten.size() == SlotCount)
        break;
      if (!Remaining) {
        markIncomplete();
        Inherit = false;
        break;
      }
      --Remaining;
      const MedOp &Op = B.Ops[I - 1];
      if (VariableLists && !Depth && Op.Opcode != NdOp::STORE &&
          !preparesVariadicArgument(C, Op))
        markIncomplete();
      if (FrameImage && Depth == 0 && Op.Opcode == NdOp::INDIR_CALL &&
          Op.MemoryOrdering == NdMemoryOrdering::None && Local.size() == 1 &&
          Local.begin()->first == Base &&
          reusesWin32StreamSlot(C, *FrameImage, I - 1,
                                Local.begin()->second.Value)) {
        if (ReusedStreamSlot)
          *ReusedStreamSlot = true;
        // Earlier arguments must be present in this very block. Never
        // propagate the exception to a predecessor or an earlier call.
        Inherit = false;
        continue;
      }
      if (endsCallStackSetup(Op) || Op.Opcode == NdOp::ATOMIC_XCHG ||
          Op.Opcode == NdOp::ATOMIC_ADD || Op.Opcode == NdOp::ATOMIC_CMPXCHG ||
          Op.MemoryOrdering != NdMemoryOrdering::None) {
        markIncomplete();
        Inherit = false;
        break;
      }
      // The results an earlier Go call left in the frame
      // (storeGoStackCallResults) end the setup of a call through a pointer
      // as that call does: no callee says it reads their words.
      if (C.CI.IsIndirect && storesGoStackCallResult(B.Ops, I - 1)) {
        Inherit = false;
        break;
      }
      if (Cursor && IsSP(Op.Output) && Op.Output == *Cursor) {
        Cursor = Op.Opcode == NdOp::INT_SUB && Op.NumInputs == 2 &&
                         IsSP(Op.Inputs[0]) && Op.Inputs[1].isConst() &&
                         Op.Inputs[1].ConstVal == uint64_t(Word) &&
                         !isAddressProvenance(Op.Inputs[1].Provenance) &&
                         CursorOffset < Limit - Word
                     ? &Op.Inputs[0]
                     : nullptr;
        CursorOffset += Word;
      }
      if (Op.Opcode != NdOp::STORE)
        continue;
      auto Offset =
          Op.NumInputs == 2 ? C.CallStackOffset(Op.Inputs[0]) : std::nullopt;
      if (!Offset && Cursor && Op.NumInputs == 2 && IsSP(Op.Inputs[0]) &&
          Op.Inputs[0] == *Cursor)
        Offset = CursorOffset;
      if (!Offset && FrameImage && storesWin32DataObject(*FrameImage, Op))
        continue;
      if (!Offset || !Op.Inputs[1].Size ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          *Offset > INT64_MAX - Op.Inputs[1].Size) {
        markIncomplete();
        Inherit = false; // A may-alias write hides all earlier stores.
        break;
      }
      const int64_t StoreEnd = *Offset + Op.Inputs[1].Size;
      if (VariableLists && !Depth &&
          (Op.Output.Size || *Offset < Base || *Offset >= Limit ||
           (*Offset - Base) % Word || Op.Inputs[1].Size != Word ||
           Overwritten.count(*Offset)))
        markIncomplete();
      // CALL's return PC below the arguments and spills above them do
      // not hide earlier pushes. A local still kills each byte it covers.
      if (StoreEnd <= Base || *Offset >= Limit)
        continue;
      const bool FrameLocal = C.IsFrameLocal && C.IsFrameLocal(Op.Inputs[0]);
      for (int64_t Slot = Base; Slot < Limit; Slot += Word) {
        if (*Offset >= Slot + Word || StoreEnd <= Slot ||
            Overwritten.count(Slot))
          continue;
        // The local byte scan owns a subword store in the call block.
        // Only the Linux fixed-tail proof requests direct AArch64 joins.
        // Retain the carrier for bytes the subword did not overwrite.
        if (!Depth && Joins && C.TheArch == Arch::AArch64 && !C.CI.IsIndirect &&
            *Offset >= Slot && StoreEnd <= Slot + Word &&
            Op.Inputs[1].Size < Word && !FrameLocal &&
            !isIncomingRegisterSave(C.TRI, C.Format, Op.Inputs[1], &C.Func))
          continue;
        // An interior write can update a previously initialized argument.
        // Keep looking for its full store. An aligned narrow scalar starts
        // a new argument and always kills the earlier value.
        if (JoinVariadicWords && Joins && !FrameLocal && *Offset > Slot &&
            StoreEnd <= Slot + Word && !Op.Output.Size &&
            Op.Inputs[1].Kind != MedVar::Unspecified &&
            !isIncomingRegisterSave(C.TRI, C.Format, Op.Inputs[1], &C.Func) &&
            !holdsUndefinedIncomingScratch(C.Func, C.TheArch, C.Format,
                                           Op.Inputs[1])) {
          Patched.try_emplace(
              Slot, CallSetupStackReload{
                        Op.Inputs[0], static_cast<uint16_t>(*Offset - Slot)});
          markIncomplete();
          continue;
        }
        Overwritten.insert(Slot);
        if (FrameLocal) {
          markIncomplete();
          continue;
        }
        // An aligned scalar keeps its actual width (a Win64 int store is
        // four bytes in an eight-byte slot). Never complete its upper bytes
        // from another store or reinterpret an interior byte as a new slot.
        if (*Offset == Slot && Op.Inputs[1].Size <= Word &&
            (Op.Inputs[1].Size & (Op.Inputs[1].Size - 1)) == 0 &&
            !isIncomingRegisterSave(C.TRI, C.Format, Op.Inputs[1], &C.Func))
          Local.emplace(Slot, StoredWord{Op.Inputs[1], &Op});
        // A partial scalar write cannot prove an entire required carrier.
        // Keep concrete evidence for complete aligned lanes. A slot number
        // alone cannot certify what a later local scan reconstructs.
        const bool WholeWideStore =
            *Offset % Word == 0 && Op.Inputs[1].Size > Word &&
            Op.Inputs[1].Size % Word == 0 &&
            !isIncomingRegisterSave(C.TRI, C.Format, Op.Inputs[1], &C.Func);
        if (WholeWideStore && Depth == 0 && WideSlots)
          WideSlots->emplace(
              Slot, CallSetupStackLane{Op.Inputs[1],
                                       static_cast<uint16_t>(Slot - *Offset)});
        if (Incomplete && (!Local.count(Slot) || Op.Inputs[1].Size < Word) &&
            (!WholeWideStore || Depth != 0 || !WideSlots))
          markIncomplete();
      }
    }
    if (Overwritten.size() == SlotCount)
      Inherit = false;
    Stores Common;
    Arms IncomingJoins;
    const bool JoinHere = Joins && B.Preds.size() > 1;
    const auto CanJoin = [&](int64_t Offset, const StoredWord &Value) {
      // A patch at the call needs a complete initializer on every edge.
      return !Value.Patched &&
             (Depth || !Patched.count(Offset) || FullStore(Value.Origin));
    };
    if (Incomplete && Inherit &&
        ((!B.isFunctionEntry(C.Func.Entry) &&
          (Independent || !B.ExceptionalPreds.empty() || B.Preds.empty())) ||
         (B.isFunctionEntry(C.Func.Entry) &&
          (!B.Preds.empty() || !B.ExceptionalPreds.empty()))))
      markIncomplete();
    if (Inherit && !Independent && B.ExceptionalPreds.empty() &&
        !B.Preds.empty() && !B.isFunctionEntry(C.Func.Entry)) {
      bool First = true;
      std::set<int> Preds;
      for (int Id : B.Preds) {
        const MedBlock *P = Blocks.first(Id);
        if (!Remaining || !Preds.insert(Id).second || !P ||
            std::count(P->Succs.begin(), P->Succs.end(), B.Id) != 1) {
          markIncomplete();
          Common.clear();
          IncomingJoins.clear();
          break;
        }
        --Remaining;
        Stores Incoming = Visit(*P, P->Ops.size(), Depth + 1);
        if (First) {
          if (JoinHere)
            for (const auto &[Offset, Value] : Incoming) {
              if (!Remaining) {
                markIncomplete();
                return {};
              }
              --Remaining;
              if (CanJoin(Offset, Value))
                IncomingJoins[Offset].emplace_back(Id, Value.Value);
            }
          Common = std::move(Incoming);
          First = false;
        } else {
          if (!Depth && VariableLists && !Partial)
            PadShorter(Local, Common, Incoming, IncomingJoins);
          if (Incomplete && (Common.size() != Incoming.size() ||
                             llvm::any_of(Common, [&](const auto &Item) {
                               const auto Other = Incoming.find(Item.first);
                               return Other == Incoming.end() ||
                                      !same(Item.second.Value,
                                            Other->second.Value);
                             })))
            markIncomplete();
          for (auto It = Common.begin(); It != Common.end();) {
            const auto Other = Incoming.find(It->first);
            if (Other == Incoming.end() ||
                !same(It->second.Value, Other->second.Value)) {
              It = Common.erase(It);
              continue;
            }
            // Equal values stored on separate paths need not have the
            // same SSA address available at the call.
            if (It->second.Origin != Other->second.Origin)
              It->second.Origin = nullptr;
            It->second.Patched |= Other->second.Patched;
            ++It;
          }
          for (auto It = IncomingJoins.begin(); It != IncomingJoins.end();) {
            if (!Remaining) {
              markIncomplete();
              return {};
            }
            --Remaining;
            const auto Other = Incoming.find(It->first);
            const auto &FirstValue = It->second.front().second;
            if (Other == Incoming.end() || !CanJoin(It->first, Other->second) ||
                bytes(FirstValue) != bytes(Other->second.Value)) {
              It = IncomingJoins.erase(It);
            } else {
              It->second.emplace_back(Id, Other->second.Value);
              ++It;
            }
          }
        }
        if (Common.empty() && IncomingJoins.empty() &&
            (!Incomplete || *Incomplete))
          break;
      }
    }
    for (int64_t Slot : Overwritten) {
      Common.erase(Slot);
      IncomingJoins.erase(Slot);
    }
    Common.insert(Local.begin(), Local.end());
    for (const auto &[Slot, Patch] : Patched) {
      const auto It = Common.find(Slot);
      // When different stores supply the word, neither address needs to
      // dominate the call. The patch in the call block reaches it, and
      // the aligned slot is a known distance back from that write.
      const bool Complete = IncomingJoins.erase(Slot) != 0;
      if (!Depth && Complete && (It == Common.end() || !It->second.Origin) &&
          Patch.Address.Size == Word &&
          (Patch.Address.Kind == MedVar::Temp ||
           Patch.Address.Kind == MedVar::Reg)) {
        Joins->Reloads.emplace(Slot, Patch);
        Common.erase(Slot);
      } else if (It != Common.end())
        It->second.Patched = true;
    }
    if (JoinHere) {
      for (const auto &[Offset, Value] : Common)
        IncomingJoins.erase(Offset);
      for (auto &[Offset, Args] : IncomingJoins) {
        if (!Remaining) {
          markIncomplete();
          return {};
        }
        --Remaining;
        const size_t Index = Joins->Nodes.size();
        const uint16_t Bytes = bytes(Args.front().second);
        Joins->Nodes.push_back({B.Id, Bytes, std::move(Args)});
        Common.emplace(Offset, StoredWord{Index});
      }
    }
    Active.erase(B.Id);
    return Common;
  };
  const Stores Reaching = Visit(C.Blk, C.CallIdx, 0);
  if (!Remaining) {
    markIncomplete();
    if (Joins)
      *Joins = {};
    if (WideSlots)
      WideSlots->clear();
    return {};
  }
  std::map<int64_t, MedVar> Result;
  for (const auto &[Offset, Value] : Reaching) {
    if (Value.Patched) {
      const MedOp *Store = Value.Origin;
      if (FullStore(Store))
        Joins->Reloads.emplace(Offset, CallSetupStackReload{Store->Inputs[0]});
      continue;
    }
    if (const auto *Scalar = std::get_if<MedVar>(&Value.Value))
      Result.emplace(Offset, *Scalar);
    else
      Joins->Slots.emplace(Offset, std::get<size_t>(Value.Value));
  }
  return Result;
}

std::map<int64_t, MedVar> reachingDirectCallStores(
    const MedFunc &Func, const MedBlock &Block, int CallIdx,
    const BinaryImage &Image, int Words,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> CallOffset) {
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Format = Image.abiFormat();
  const auto Layout = TRI.integerArgumentLayout(Format);
  MedCallInfo Direct;
  std::vector<bool> Found, FromStack;
  return callSetupStackStores({Func, Block, CallIdx, Direct, TRI, Image.Arch,
                               Format, Layout, Direct.Args, Found, FromStack,
                               Words, CallOffset});
}

// Address = Base + Offset modulo the original address width. Offset owns the
// width; no rewrite may change it or peel a width-changing conversion.
struct ReducedAddress {
  MedVar Base;
  llvm::APInt Offset;
};

static bool consumeCallTargetWork(size_t *Remaining) {
  if (!Remaining)
    return true;
  if (!*Remaining)
    return false;
  --*Remaining;
  return true;
}

static bool sameAddressValue(const MedVar &A, const MedVar &B) {
  return A.Kind == B.Kind && A.Id == B.Id && A.SSAVer == B.SSAVer &&
         A.RegOff == B.RegOff && A.Size == B.Size && A.TheArch == B.TheArch &&
         A.RenameTag == B.RenameTag;
}

// Stop at an opaque value when the next operation cannot be peeled exactly.
// The already-proven suffix remains usable, including when two accesses share
// the same conversion result. Invalid widths and conflicting definitions fail.
static std::optional<ReducedAddress>
reduceAddr(const MedBlock &Blk, const MedVar &V, size_t *Remaining = nullptr,
           std::optional<size_t> Before = std::nullopt,
           Arch Architecture = Arch::Unknown) {
  if (V.Size == 0 || V.Size > 8)
    return std::nullopt;
  const auto Operations =
      llvm::ArrayRef(Blk.Ops).take_front(Before.value_or(Blk.Ops.size()));
  ReducedAddress Result{V, llvm::APInt(V.Size * 8u, 0)};
  for (unsigned Depth = 0;
       Depth <= ::neverd::limits::ir::kMedABIPassSupportReduceAddrDepthLimit;
       ++Depth) {
    const MedVar &Cur = Result.Base;
    if (Cur.isConst())
      break;
    const MedOp *Def = nullptr;
    for (const auto &Op : Operations) {
      if (!consumeCallTargetWork(Remaining))
        return std::nullopt;
      // STOREs and control-flow operations have no defining output. Their
      // default Temp/id=0 must not conflict with a real temporary definition.
      if (Op.Output.Size == 0 || Op.Output.Kind != Cur.Kind ||
          Op.Output.Id != Cur.Id || Op.Output.SSAVer != Cur.SSAVer ||
          Op.Output.RegOff != Cur.RegOff)
        continue;
      if (Def || !sameAddressValue(Op.Output, Cur))
        return std::nullopt;
      Def = &Op;
    }
    if (!Def)
      break;

    const MedVar *Next = nullptr;
    switch (Def->Opcode) {
    case NdOp::COPY:
      if (Def->NumInputs == 1 && Def->Inputs[0].Size == Cur.Size)
        Next = &Def->Inputs[0];
      break;
    case NdOp::INT_ZEXT:
      // i386 lifts [ebp + displacement] as a 32-bit sum followed by
      // address widening. Compare such spills in the original domain,
      // never commute an outer addition across the extension.
      if (Cur.TheArch == Arch::X86 && Cur.Size == 8 && Def->NumInputs == 1 &&
          Def->Inputs[0].Size == 4 && Result.Offset.isZero()) {
        Result.Offset = llvm::APInt(32, 0);
        Next = &Def->Inputs[0];
      }
      break;
    case NdOp::INT_SEXT:
      // n32 propagates a high ELF32 slot as a complete four-byte address.
      // Evaluate its actual extension in the GPR before adding any offset.
      if (hasMIPS32BitAddressIn64BitGPR(Architecture) && Cur.Size == 8 &&
          Def->NumInputs == 1 && Def->Inputs[0].Size == 4 &&
          Def->Inputs[0].isConst() &&
          isExactAddressProvenance(Def->Inputs[0].Provenance)) {
        const auto &Word = Def->Inputs[0];
        Result.Base =
            MedVar::makeConst(llvm::SignExtend64<32>(Word.ConstVal), Cur.Size,
                              Word.Provenance, Word.AddressOwnerVA);
        return Result;
      }
      break;
    case NdOp::SUBBYTES:
      if (Def->NumInputs == 2 && Def->Inputs[0].Size == Cur.Size &&
          Def->Inputs[1].isConst() && Def->Inputs[1].ConstVal == 0)
        Next = &Def->Inputs[0];
      break;
    case NdOp::INT_ADD:
    case NdOp::INT_SUB: {
      if (Def->NumInputs != 2)
        break;
      const unsigned C = Def->Inputs[1].isConst() ? 1 : 0;
      const MedVar &Constant = Def->Inputs[C];
      const MedVar &Base = Def->Inputs[1 - C];
      if (!Constant.isConst() || Base.Size != Cur.Size || Constant.Size == 0 ||
          Constant.Size > 8 || (Def->Opcode == NdOp::INT_SUB && C != 1))
        break;
      // Match arithmetic Coerce: truncate the constant at its own width,
      // then zero-extend or truncate to the operation's fixed output width.
      llvm::APInt Delta(Constant.Size * 8u, Constant.ConstVal,
                        /*isSigned=*/false, /*implicitTrunc=*/true);
      Delta = Delta.zextOrTrunc(Result.Offset.getBitWidth());
      if (Def->Opcode == NdOp::INT_ADD)
        Result.Offset += Delta;
      else
        Result.Offset -= Delta;
      Next = &Base;
      break;
    }
    default:
      break;
    }
    // Entry live-ins use self-COPY markers. Keep that exact value as the root
    // instead of spending the whole bound repeatedly visiting the marker.
    if (!Next || sameAddressValue(*Next, Cur))
      break;
    Result.Base = *Next;
  }
  return Result;
}

// To - From in one finite address domain, or unknown for unrelated bases.
// Constant bases are absolute bit patterns; all other bases require the same
// complete value identity. A zero distance proves equal starting addresses.
static std::optional<llvm::APInt>
reducedAddressDistance(const ReducedAddress &From, const ReducedAddress &To) {
  const unsigned Width = From.Offset.getBitWidth();
  if (Width != To.Offset.getBitWidth())
    return std::nullopt;
  llvm::APInt Distance = To.Offset - From.Offset;
  if (From.Base.isConst() && To.Base.isConst()) {
    Distance += llvm::APInt(Width, To.Base.ConstVal,
                            /*isSigned=*/false, /*implicitTrunc=*/true);
    Distance -= llvm::APInt(Width, From.Base.ConstVal,
                            /*isSigned=*/false, /*implicitTrunc=*/true);
  } else if (!sameAddressValue(From.Base, To.Base)) {
    return std::nullopt;
  }
  return Distance;
}

// Project byte ranges into the address ring only to prove disjointness. This
// is a conservative may-alias model, not a claim that a hardware access wraps.
static bool reducedRangesDisjoint(const llvm::APInt &Distance,
                                  uint16_t FromSize, uint16_t ToSize) {
  if (FromSize == 0 || ToSize == 0)
    return false;
  const unsigned Width = Distance.getBitWidth();
  if (Width < 64 &&
      (FromSize >= (uint64_t{1} << Width) || ToSize >= (uint64_t{1} << Width)))
    return false;
  return Distance.uge(FromSize) && (-Distance).uge(ToSize);
}

static bool preservesSpillAcrossCall(const MedBlock &Blk, int CallIndex,
                                     const MedVar &Address, uint16_t Size,
                                     const AbiSpillContext &Context, int Depth);
static std::optional<int64_t>
authenticatedStackOffset(const MedFunc &Func, const TargetRegInfo &TRI,
                         const MedVar &V, unsigned Depth = 0,
                         MedDefSiteIndex *Defs = nullptr);

// Prove a complete same-block store reaches this load. Unknown calls, aliases,
// partial overwrites and atomic accesses invalidate the earlier stored value.
static std::optional<int>
reachingStore(const MedBlock &Blk, int LoadIndex,
              const AbiSpillContext *Context = nullptr, int Depth = 0,
              size_t *Remaining = nullptr) {
  const MedOp &Load = Blk.Ops[LoadIndex];
  const MedVar *Address = safety::detail::memoryAddress(Load);
  if (!Address || Load.Output.Size == 0 ||
      Load.MemoryOrdering != NdMemoryOrdering::None ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return std::nullopt;
  const auto StackOffset =
      Context ? authenticatedStackOffset(Context->Func, Context->TRI, *Address)
              : std::nullopt;
  const auto Target = StackOffset ? std::optional<ReducedAddress>{}
                                  : reduceAddr(Blk, *Address, Remaining);
  if (!StackOffset && !Target)
    return std::nullopt;
  for (int I = LoadIndex - 1; I >= 0; --I) {
    if (!consumeCallTargetWork(Remaining))
      return std::nullopt;
    const MedOp &Op = Blk.Ops[I];
    if (Op.Opcode == NdOp::INTRINSIC && isAbiRecoveryBarrier(Op))
      return std::nullopt;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      if (!Context || !preservesSpillAcrossCall(
                          Blk, I, *Address, Load.Output.Size, *Context, Depth))
        return std::nullopt;
      continue;
    }
    if (!safety::detail::isStackMemoryWrite(Op.Opcode))
      continue;
    const MedVar *StoreAddress = safety::detail::memoryAddress(Op);
    const MedVar *Value = safety::detail::storedValue(Op);
    if (!StoreAddress || !Value || Value->Size == 0 ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return std::nullopt;
    if (StackOffset) {
      const auto SourceOffset =
          authenticatedStackOffset(Context->Func, Context->TRI, *StoreAddress);
      if (!SourceOffset)
        return std::nullopt;
      if (!safety::detail::stackRangesOverlap(*SourceOffset, Value->Size,
                                              *StackOffset, Load.Output.Size))
        continue;
      return *SourceOffset == *StackOffset && Value->Size == Load.Output.Size
                 ? std::optional<int>(I)
                 : std::nullopt;
    }
    const auto Source = reduceAddr(Blk, *StoreAddress, Remaining);
    if (!Source)
      return std::nullopt;
    const auto Distance = reducedAddressDistance(*Source, *Target);
    if (!Distance)
      return std::nullopt;
    if (reducedRangesDisjoint(*Distance, Value->Size, Load.Output.Size))
      continue;
    if (Distance->isZero() && Value->Size == Load.Output.Size)
      return I;
    return std::nullopt;
  }
  return std::nullopt;
}

// Resolve an indirect call target to a constant code address when the call goes
// through a function pointer that provably holds a known function (`fp = &F;
// ...; fp(...)`).  Follows COPY / width-cast chains and a single stack-slot
// store/load round trip (the pointer parked in a local), matching the load's
// address to a prior store's address by structural equality (reduceAddr /
// reducedAddressDistance). Returns the address, or 0 when not provable -- a
// conservative best effort within the call's own block that never changes
// behavior unless the target is proven, so non-resolvable indirect calls keep
// their existing (heuristic) handling.
va_t resolveIndirectTargetAddr(const MedBlock &Blk, int FromIdx,
                               const MedVar &V, int Depth,
                               const AbiSpillContext *Context) {
  if (Depth > ::neverd::limits::ir::
                  kMedABIPassSupportResolveIndirectTargetAddrDepthLimit ||
      (Context && V.Size != Context->TRI.PointerSize))
    return 0;
  if (V.isConst())
    return V.ConstVal;
  int DefIdx = -1;
  for (int J = FromIdx - 1; J >= 0; --J) {
    const auto &O = Blk.Ops[J];
    if (O.Output.Kind == V.Kind && O.Output.Id == V.Id &&
        O.Output.SSAVer == V.SSAVer && O.Output.RegOff == V.RegOff) {
      DefIdx = J;
      break;
    }
  }
  if (DefIdx < 0)
    return 0;
  const MedOp &Def = Blk.Ops[DefIdx];
  if (Context && Def.Output.Size != V.Size)
    return 0;
  switch (Def.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    return Def.NumInputs >= 1
               ? resolveIndirectTargetAddr(Blk, DefIdx, Def.Inputs[0],
                                           Depth + 1, Context)
               : 0;
  case NdOp::SUBBYTES:
    return (Def.NumInputs >= 2 && Def.Inputs[1].isConst() &&
            Def.Inputs[1].ConstVal == 0)
               ? resolveIndirectTargetAddr(Blk, DefIdx, Def.Inputs[0],
                                           Depth + 1, Context)
               : 0;
  case NdOp::LOAD: {
    const auto Store = reachingStore(Blk, DefIdx, Context, Depth);
    if (!Store)
      return 0;
    return resolveIndirectTargetAddr(
        Blk, *Store, *safety::detail::storedValue(Blk.Ops[*Store]), Depth + 1,
        Context);
  }
  default:
    return 0;
  }
}

/// What the sum of an address computation is, from the constant \p Base it
/// adds its displacements to: `adrp; add` completes a page fragment into an
/// address, as MedIR's own fold of the pair has it
/// (LowToMedConverter::propagate), and a displacement leaves an address one.
/// Any other base, a scalar included, stays what it was.
static ConstantAddressProvenance
completedAddressProvenance(const MedVar &Base) {
  return Base.Provenance == ConstantAddressProvenance::AddressFragment
             ? ConstantAddressProvenance::Address
             : Base.Provenance;
}

// The initial address may point to an entire table. Use a nonzero field
// displacement only when a unique ELF object covers the complete read.
static bool initialCallbackField(const BinaryImage &Image, va_t Object,
                                 va_t Slot, size_t *WorkRemaining) {
  const unsigned Width = Image.getPointerSize();
  if (Slot < Object || Width > InvalidVA - Slot || Slot % Width ||
      !Image.CodePtrRelocSlots.contains(Slot) ||
      Image.hasBytePatchIn(Slot, Width) ||
      overlapsRuntimeCallablePointerSlot(Image, Slot, Width))
    return false;
  if (Slot == Object)
    return true;
  const auto *Section = Image.getSectionFor(Object);
  if (!Section || !Section->contains(Slot + Width - 1))
    return false;
  const va_t End = Slot + Width;
  uint64_t Size = 0;
  for (const auto &Extent : Image.ExactDataObjects) {
    if (!consumeCallTargetWork(WorkRemaining))
      return false;
    if (Extent.Evidence != ExactDataObjectEvidence::ELFObjectSymbol ||
        !Extent.Size || Extent.Base >= End ||
        (Extent.Base < Object && Object - Extent.Base >= Extent.Size))
      continue;
    if (Extent.Base != Object || Extent.Size < End - Object ||
        Extent.Size > Section->Size - (Object - Section->VA) ||
        (Size && Size != Extent.Size))
      return false;
    Size = Extent.Size;
  }
  return Size != 0;
}

static std::optional<MedCallTarget> resolveMedCallTargetImpl(
    const MedBlock &Block, size_t Before, const MedVar &Value,
    size_t *WorkRemaining, Arch Architecture, const BinaryImage *Image,
    unsigned Depth, std::optional<va_t> *InitialCallback = nullptr) {
  if (Before > Block.Ops.size() || !Value.Size || Value.Size > 8)
    return std::nullopt;
  MedVar Current = Value;
  for (; Depth < limits::kCallTargetSlotDepth; ++Depth) {
    if (!consumeCallTargetWork(WorkRemaining))
      return std::nullopt;
    if (Current.isConst())
      return MedCallTarget{Current.ConstVal, false, 0, Current.Provenance};
    const MedOp *Definition = nullptr;
    for (size_t I = Before; I-- > 0;) {
      if (!consumeCallTargetWork(WorkRemaining))
        return std::nullopt;
      if (sameAddressValue(Block.Ops[I].Output, Current)) {
        Definition = &Block.Ops[I];
        Before = I;
        break;
      }
    }
    if (!Definition || !Definition->NumInputs ||
        Definition->Output.Size != Value.Size)
      return std::nullopt;
    const auto &Def = *Definition;
    if ((Def.Opcode == NdOp::COPY && Def.NumInputs == 1) ||
        (Def.Opcode == NdOp::SUBBYTES && Def.NumInputs == 2 &&
         Def.Inputs[1].isConst() && Def.Inputs[1].ConstVal == 0)) {
      if (Def.Inputs[0].Size != Value.Size)
        return std::nullopt;
      Current = Def.Inputs[0];
      continue;
    }
    // n32 LW carries an entire ELF32 function pointer sign-extended in a
    // 64-bit GPR. Preserve the original load occurrence and its memory proof.
    if (hasMIPS32BitAddressIn64BitGPR(Architecture) &&
        Def.Opcode == NdOp::INT_SEXT && Def.NumInputs == 1 && Value.Size == 8 &&
        Def.Inputs[0].Size == 4 &&
        Def.MemoryOrdering == NdMemoryOrdering::None &&
        Def.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      auto Slot = resolveMedCallTargetImpl(Block, Before, Def.Inputs[0],
                                           WorkRemaining, Architecture, Image,
                                           Depth + 1, InitialCallback);
      if (Slot && Slot->ThroughSlot) {
        if (llvm::isInt<32>(int64_t(Slot->Address)))
          Slot->Address = uint32_t(Slot->Address);
        return Slot;
      }
      return std::nullopt;
    }
    // LEA/ADR arithmetic is a callable value, not pointer storage. Prove its
    // finite-width value before summaries and SSA decide which entry inputs
    // the call reads. Later propagation cannot restore a discarded argument.
    if ((Def.Opcode == NdOp::INT_ADD || Def.Opcode == NdOp::INT_SUB) &&
        Def.MemoryOrdering == NdMemoryOrdering::None &&
        Def.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      const auto Address =
          reduceAddr(Block, Current, WorkRemaining, Before + 1);
      if (Address && Address->Base.isConst()) {
        llvm::APInt Bits(Address->Offset.getBitWidth(), Address->Base.ConstVal,
                         false, true);
        Bits += Address->Offset;
        return MedCallTarget{Bits.getZExtValue(), false, 0,
                             completedAddressProvenance(Address->Base)};
      }
      return std::nullopt;
    }
    if (Def.Opcode != NdOp::LOAD || Def.NumInputs != 1 ||
        Def.MemoryOrdering != NdMemoryOrdering::None ||
        Def.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return std::nullopt;
    if (const auto Store = reachingStore(Block, static_cast<int>(Before),
                                         nullptr, 0, WorkRemaining)) {
      Current = *safety::detail::storedValue(Block.Ops[*Store]);
      Before = *Store;
      continue;
    }
    const auto Address =
        reduceAddr(Block, Def.Inputs[0], WorkRemaining, Before, Architecture);
    if (Address && Address->Base.isConst()) {
      llvm::APInt Slot(Address->Offset.getBitWidth(), Address->Base.ConstVal,
                       false, true);
      Slot += Address->Offset;
      return MedCallTarget{Slot.getZExtValue(), true, Before,
                           completedAddressProvenance(Address->Base)};
    }
    // MinGW's immutable .refptr loads the address of an IAT slot before
    // the actual runtime load. Authenticate that address at the same early
    // proof boundary as spills, before summaries discard incoming arguments.
    // Preserve the outer LOAD occurrence and never fold the mutable IAT.
    if (Address && Image && Image->Arch == Architecture &&
        Value.Size == Image->getPointerSize()) {
      // n32 uses a sign-extended LW for the object's address as well as
      // for the callback. A full-width LD would read a different object.
      const bool WideBase = Address->Base.Size != Value.Size;
      if (WideBase && (!hasMIPS32BitAddressIn64BitGPR(Architecture) ||
                       Address->Base.Size != sizeof(uint64_t) ||
                       Value.Size != sizeof(uint32_t)))
        return std::nullopt;
      const auto Base =
          resolveMedCallTargetImpl(Block, Before, Address->Base, WorkRemaining,
                                   Architecture, Image, Depth + 1);
      if (!Base || !Base->ThroughSlot || !consumeCallTargetWork(WorkRemaining))
        return std::nullopt;
      if (WideBase && (Base->Address > UINT32_MAX ||
                       Block.Ops[Base->LoadIndex].Output.Size != Value.Size))
        return std::nullopt;
      auto Pointer = readImmutableImagePointer(*Image, Base->Address);
      // A linked ELF image's cell the loader binds to an object of the
      // image holds that object's address (BinaryImage::BoundObjectCells):
      // the GOT cell position-independent code loads an exported function
      // pointer's address from, before it loads the pointer to call it.
      if (!Pointer)
        if (const auto Cell = Image->BoundObjectCells.find(Base->Address);
            Cell != Image->BoundObjectCells.end())
          Pointer = Cell->second;
      // Both the local GOT cell and the loaded callback can change. Keep
      // this address separate from any proven call target.
      bool Initial = false;
      if (!Pointer && InitialCallback && !Address->Offset.isNegative() &&
          isMIPS(Architecture) &&
          Image->DataPtrRelocSlots.contains(Base->Address))
        if (const auto Local = mipsLocalGOT(*Image)) {
          Pointer = Local->initialDataAddress(*Image, Base->Address);
          Initial = Pointer.has_value();
        }
      if (Pointer) {
        if (WideBase && *Pointer > UINT32_MAX)
          return std::nullopt;
        // Apply the displacement in the GPR before recovering the ELF32
        // slot. A noncanonical result must not alias a lower address.
        llvm::APInt Slot(Address->Offset.getBitWidth(),
                         WideBase ? llvm::SignExtend64<32>(*Pointer) : *Pointer,
                         false, true);
        Slot += Address->Offset;
        if (WideBase && !Slot.isSignedIntN(32))
          return std::nullopt;
        const va_t Resolved =
            WideBase ? uint32_t(Slot.getZExtValue()) : Slot.getZExtValue();
        if (Initial) {
          if (initialCallbackField(*Image, *Pointer, Resolved, WorkRemaining))
            *InitialCallback = Resolved;
          return std::nullopt;
        }
        return MedCallTarget{Resolved, true, Before,
                             ConstantAddressProvenance::Address};
      }
    }
    return std::nullopt;
  }
  return std::nullopt;
}

std::optional<MedCallTarget>
resolveMedCallTarget(const MedBlock &Block, size_t Before, const MedVar &Value,
                     size_t *WorkRemaining, Arch Architecture,
                     const BinaryImage *Image) {
  return resolveABICallTarget(Block, Before, Value, WorkRemaining, Architecture,
                              Image, nullptr);
}

std::optional<MedCallTarget>
resolveABICallTarget(const MedBlock &Block, size_t Before, const MedVar &Value,
                     size_t *WorkRemaining, Arch Architecture,
                     const BinaryImage *Image,
                     std::optional<va_t> *InitialCallback) {
  size_t OwnWork = limits::ir::kSourceFrameAnalysisRemaining;
  if (InitialCallback)
    InitialCallback->reset();
  auto Target = resolveMedCallTargetImpl(
      Block, Before, Value, WorkRemaining ? WorkRemaining : &OwnWork,
      Architecture, Image, 0, InitialCallback);
  // A wide JALR carrier can hold a signed ELF32 pointer. Both SSA and
  // pre-SSA callers need the original word read and the exact slot key.
  if (Target && Target->ThroughSlot &&
      hasMIPS32BitAddressIn64BitGPR(Architecture) &&
      Value.Size == getTargetRegInfo(Architecture).addressRegisterBytes() &&
      (Target->Address > UINT32_MAX ||
       Block.Ops[Target->LoadIndex].Output.Size !=
           getTargetRegInfo(Architecture).PointerSize))
    return std::nullopt;
  return Target;
}

MedVar PreSSAMedCallTargets::read(MedVar Value) {
  if (!Value.isConst())
    Value.SSAVer =
        Versions[Key{Value.Kind, Value.Id, Value.RegOff, Value.Size}];
  return Value;
}

bool PreSSAMedCallTargets::version(const MedOp &Original,
                                   size_t *WorkRemaining) {
  if (!consumeCallTargetWork(WorkRemaining))
    return false;
  MedOp Op = Original;
  for (unsigned I = 0; I < Op.NumInputs; ++I)
    Op.Inputs[I] = read(Op.Inputs[I]);
  const bool Calls = Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
  if (Calls || (Op.Opcode == NdOp::INTRINSIC &&
                endsCallArgumentSetup(Op, /*RegistersOnly=*/true))) {
    const TargetRegInfo &TRI = getTargetRegInfo(Architecture);
    // A call keeps the registers the image's convention has it keep, as SSA
    // renaming has it: `lea f(%rip), %r13; call *%r13; ...; call *%r13`.
    // Go's own convention keeps none.
    const bool Convention =
        Calls && Image && !Image->ExceptionMetadata.GoModule;
    for (auto &[K, Version] : Versions) {
      if (!consumeCallTargetWork(WorkRemaining))
        return false;
      const uint64_t RegOff = std::get<2>(K);
      if (std::get<0>(K) != MedVar::Reg ||
          (Calls && RegOff == TRI.StackPointer) ||
          (Convention &&
           TRI.isCallPreserved(RegOff, std::get<3>(K), Image->abiFormat())))
        continue;
      Version = Next++;
    }
  }
  if (Op.Output.Size && !Op.Output.isConst()) {
    // A narrow write also invalidates the old wider register value. Its
    // missing definition becomes an opaque root, never the preceding bits.
    if (Op.Output.Kind == MedVar::Reg) {
      if (Op.Output.RegOff > UINT64_MAX - Op.Output.Size)
        return false;
      for (auto &[K, Version] : Versions) {
        if (!consumeCallTargetWork(WorkRemaining))
          return false;
        if (std::get<0>(K) == MedVar::Reg &&
            std::get<2>(K) < Op.Output.RegOff + Op.Output.Size &&
            Op.Output.RegOff < std::get<2>(K) + std::get<3>(K))
          Version = Next++;
      }
    }
    Op.Output.SSAVer = Versions[Key{Op.Output.Kind, Op.Output.Id,
                                    Op.Output.RegOff, Op.Output.Size}] = Next++;
  }
  for (auto &Auxiliary : Op.IntrinsicOutputs) {
    if (!consumeCallTargetWork(WorkRemaining))
      return false;
    if (Auxiliary.Size && !Auxiliary.isConst())
      Auxiliary.SSAVer = Versions[Key{Auxiliary.Kind, Auxiliary.Id,
                                      Auxiliary.RegOff, Auxiliary.Size}] =
          Next++;
  }
  Proof.Ops.push_back(std::move(Op));
  return true;
}

std::optional<MedCallTarget>
PreSSAMedCallTargets::resolve(const MedBlock &Block, const MedVar &Value,
                              size_t *WorkRemaining) {
  if (Failed || Architecture == Arch::Unknown ||
      Block.Ops.size() > limits::kMaxCallSetupStackProofWork)
    return std::nullopt;
  const auto &TRI = getTargetRegInfo(Architecture);
  const bool Wide = Value.Size != TRI.PointerSize;
  if (Wide && (!hasMIPS32BitAddressIn64BitGPR(Architecture) ||
               Value.Size != TRI.addressRegisterBytes()))
    return std::nullopt;
  size_t OwnWork = limits::ir::kSourceFrameAnalysisRemaining;
  if (!WorkRemaining)
    WorkRemaining = &OwnWork;
  // The versions of earlier operations do not depend on later ones, so the
  // block's prefix is versioned once across queries.
  while (Proof.Ops.size() < Block.Ops.size())
    if (!version(Block.Ops[Proof.Ops.size()], WorkRemaining)) {
      Failed = true;
      return std::nullopt;
    }
  auto Target = resolveMedCallTarget(Proof, Proof.Ops.size(), read(Value),
                                     WorkRemaining, Architecture, Image);
  if (Wide && Target && !Target->ThroughSlot)
    return std::nullopt;
  return Target;
}

std::optional<MedCallTarget>
resolvePreSSAMedCallTarget(const MedBlock &Block, const MedVar &Value,
                           Arch Architecture, size_t *WorkRemaining,
                           const BinaryImage *Image) {
  return PreSSAMedCallTargets(Architecture, Image)
      .resolve(Block, Value, WorkRemaining);
}

std::map<size_t, MedCallTarget>
resolveLowBlockCallTargets(const LowBlock &Block, Arch Architecture,
                           size_t *WorkRemaining, const BinaryImage *Image) {
  std::map<size_t, MedCallTarget> Result;
  if (Architecture == Arch::Unknown ||
      Block.Ops.size() > limits::kMaxCallSetupStackProofWork ||
      std::none_of(Block.Ops.begin(), Block.Ops.end(), [](const LowOp &O) {
        return O.Opcode == NdOp::INDIR_CALL && O.NumInputs == 1 &&
               !O.Inputs[0].isConst();
      }))
    return Result;
  size_t OwnWork = limits::ir::kSourceFrameAnalysisRemaining;
  if (!WorkRemaining)
    WorkRemaining = &OwnWork;
  using Key = std::tuple<VnodeSpace, uint64_t, uint16_t>;
  std::map<Key, int> Identities;
  const auto Convert = [&](const NdVar &V) {
    if (V.isConst())
      return MedVar::makeConst(V.Offset, V.Size, V.Provenance,
                               V.AddressOwnerVA);
    MedVar M;
    M.Size = V.Size;
    M.TheArch = Architecture;
    M.Kind = V.isReg() ? MedVar::Reg : MedVar::Temp;
    if (V.isReg())
      M.RegOff = V.Offset;
    if (!V.isReg() && !V.isTemp())
      return MedVar::makeUnspecified(V.Size, Architecture);
    const auto [It, Inserted] = Identities.try_emplace(
        Key{V.Space, V.Offset, V.Size}, static_cast<int>(Identities.size()));
    M.Id = It->second;
    return M;
  };
  MedBlock Prefix;
  PreSSAMedCallTargets Targets(Architecture, Image);
  for (size_t I = 0; I < Block.Ops.size(); ++I) {
    if (!consumeCallTargetWork(WorkRemaining))
      return {};
    const auto &O = Block.Ops[I];
    if (O.NumInputs > std::size(O.Inputs))
      return {};
    if (O.Opcode == NdOp::INDIR_CALL && O.NumInputs == 1 &&
        !O.Inputs[0].isConst())
      if (const auto Target =
              Targets.resolve(Prefix, Convert(O.Inputs[0]), WorkRemaining))
        Result.emplace(I, *Target);
    MedOp M;
    M.Opcode = O.Opcode;
    M.Addr = O.Addr;
    M.OriginSeq = O.Seq;
    M.MemoryOrdering = O.MemoryOrdering;
    M.MemoryAddressSpace = O.MemoryAddressSpace;
    M.Output = Convert(O.Output);
    for (unsigned J = 0; J < O.NumInputs; ++J)
      M.addInput(Convert(O.Inputs[J]));
    Prefix.Ops.push_back(std::move(M));
  }
  return *WorkRemaining ? Result : std::map<size_t, MedCallTarget>();
}

static int defIndexInBlock(const MedBlock &Blk, int FromIdx, const MedVar &V) {
  for (int J = FromIdx - 1; J >= 0; --J) {
    const auto &O = Blk.Ops[J];
    if (O.Output.Kind == V.Kind && O.Output.Id == V.Id &&
        O.Output.SSAVer == V.SSAVer && O.Output.RegOff == V.RegOff)
      return J;
  }
  return -1;
}

static int peelCopyDefIndex(const MedBlock &Blk, int FromIdx, MedVar &V) {
  int Idx = defIndexInBlock(Blk, FromIdx, V);
  for (int Depth = 0;
       Idx >= 0 &&
       Depth <
           ::neverd::limits::ir::kMedABIPassSupportPeelCopyDefIndexDepthLimit;
       ++Depth) {
    const MedOp &Def = Blk.Ops[Idx];
    if ((Def.Opcode != NdOp::COPY && Def.Opcode != NdOp::INT_ZEXT &&
         Def.Opcode != NdOp::INT_SEXT && Def.Opcode != NdOp::SUBBYTES) ||
        Def.NumInputs < 1)
      return Idx;
    if (Def.Opcode == NdOp::SUBBYTES &&
        (Def.NumInputs < 2 || !Def.Inputs[1].isConst() ||
         Def.Inputs[1].ConstVal != 0))
      return Idx;
    V = Def.Inputs[0];
    Idx = defIndexInBlock(Blk, Idx, V);
  }
  return Idx;
}

static MedVar argRegSourceValue(const MedOp &Op);

std::optional<MedVar>
vtableCallObject(const MedFunc &Func, const MedBlock &Blk, int CallIdx,
                 const MedVar &Target, const TargetRegInfo &TRI,
                 const IntegerArgumentLayout &Layout, BinaryFormat Format,
                 const MedBlockIdIndex &Blocks, size_t &WorkRemaining) {
  if (CallIdx <= 0 || Target.isConst() || Layout.Registers.empty())
    return std::nullopt;
  MedVar Slot = Target;
  const int SlotIdx = peelCopyDefIndex(Blk, CallIdx, Slot);
  if (SlotIdx < 0)
    return std::nullopt;
  const MedOp &SlotLoad = Blk.Ops[SlotIdx];
  if (SlotLoad.Opcode != NdOp::LOAD || SlotLoad.NumInputs < 1)
    return std::nullopt;
  MedVar Addr = SlotLoad.Inputs[0];
  const int AddrIdx = peelCopyDefIndex(Blk, SlotIdx, Addr);
  if (AddrIdx < 0)
    return std::nullopt;
  const MedOp &Address = Blk.Ops[AddrIdx];
  // Slot zero loads directly from the vfptr; it needs no intervening ADD.
  int VtblIdx = AddrIdx;
  if ((Address.Opcode == NdOp::INT_ADD || Address.Opcode == NdOp::INT_OR) &&
      Address.NumInputs == 2) {
    const MedVar *Vtbl = Address.Inputs[1].isConst()   ? &Address.Inputs[0]
                         : Address.Inputs[0].isConst() ? &Address.Inputs[1]
                                                       : nullptr;
    if (!Vtbl)
      return std::nullopt;
    MedVar VtblVal = *Vtbl;
    VtblIdx = peelCopyDefIndex(Blk, AddrIdx, VtblVal);
  }
  if (VtblIdx < 0)
    return std::nullopt;
  const MedOp &VtblLoad = Blk.Ops[VtblIdx];
  if (VtblLoad.Opcode != NdOp::LOAD || VtblLoad.NumInputs < 1)
    return std::nullopt;
  MedVar Object = VtblLoad.Inputs[0];
  const uint64_t Register = Layout.Registers.front();
  if (Object.isConst() || Object.Size != TRI.PointerSize)
    return std::nullopt;
  // Local full-width copies do not change the observed pointer. Width-changing
  // aliases cannot establish the identity of a complete receiver.
  int ObjectBefore = VtblIdx;
  for (int Depth = 0;
       Object.Kind == MedVar::Temp &&
       Depth < limits::ir::kMedABIPassSupportPeelCopyDefIndexDepthLimit;
       ++Depth) {
    const int Idx = defIndexInBlock(Blk, ObjectBefore, Object);
    if (Idx < 0)
      break;
    const MedOp &Def = Blk.Ops[Idx];
    if (Def.Opcode != NdOp::COPY || Def.NumInputs != 1 ||
        Def.Inputs[0].Size != Object.Size || Def.Inputs[0].isConst() ||
        sameAddressValue(Def.Inputs[0], Object))
      break;
    Object = Def.Inputs[0];
    ObjectBefore = Idx;
  }
  const auto WritesArgument = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size &&
           V.RegOff < Register + TRI.PointerSize &&
           Register < V.RegOff + V.Size;
  };
  if ((Object.Kind == MedVar::Reg || Object.Kind == MedVar::Param) &&
      Object.RegOff == Register) {
    for (int I = ObjectBefore; I < CallIdx; ++I) {
      const MedOp &Op = Blk.Ops[I];
      if (WritesArgument(Op.Output) ||
          llvm::any_of(Op.IntrinsicOutputs, WritesArgument) ||
          isAbiRecoveryBarrier(Op) ||
          callClobbersRegister(Op, Register, TRI.PointerSize, TRI, Format))
        return std::nullopt;
    }
    return Object;
  }
  // Copy propagation can replace the vfptr load's register operand with its
  // temporary source in an earlier block. Require that exact SSA value in the
  // physical argument register on every incoming path; a single matching
  // predecessor or a callback-table address is insufficient evidence.
  llvm::DenseSet<int> Seen;
  llvm::SmallVector<std::pair<const MedBlock *, int>, 8> Work{{&Blk, CallIdx}};
  bool FoundWrite = false;
  while (!Work.empty()) {
    const auto [Block, Before] = Work.pop_back_val();
    // The seed scans only the prefix before this call. A loop back to its
    // block must inspect the complete prior iteration, including the call.
    if (Before == static_cast<int>(Block->Ops.size()) &&
        !Seen.insert(Block->Id).second)
      continue;
    if (!consumeCallTargetWork(&WorkRemaining))
      return std::nullopt;
    bool Matched = false;
    for (int I = Before - 1; I >= 0; --I) {
      if (!consumeCallTargetWork(&WorkRemaining))
        return std::nullopt;
      const MedOp &Op = Block->Ops[I];
      if (isAbiRecoveryBarrier(Op) ||
          callClobbersRegister(Op, Register, TRI.PointerSize, TRI, Format) ||
          llvm::any_of(Op.IntrinsicOutputs, WritesArgument))
        return std::nullopt;
      if (!WritesArgument(Op.Output))
        continue;
      if (Op.Output.RegOff != Register || Op.Output.Size != TRI.PointerSize ||
          !sameAddressValue(argRegSourceValue(Op), Object))
        return std::nullopt;
      Matched = FoundWrite = true;
      break;
    }
    if (Matched)
      continue;
    if (llvm::any_of(
            Block->Phis,
            [&](const PhiNode &Phi) { return WritesArgument(Phi.Output); }) ||
        Block->Preds.empty() || !Block->ExceptionalPreds.empty() ||
        Block == &Func.Blocks.front() ||
        Func.ModuleAnalysisRoots.contains(Block->StartAddr))
      return std::nullopt;
    for (const int Id : Block->Preds) {
      const MedBlock *Pred = Blocks.last(Id);
      if (!Pred)
        return std::nullopt;
      Work.emplace_back(Pred, static_cast<int>(Pred->Ops.size()));
    }
  }
  return FoundWrite ? std::optional<MedVar>(Object) : std::nullopt;
}

std::optional<int>
resolveIndirectTargetArgIdx(const MedBlock &Blk, int FromIdx,
                            const TargetRegInfo &TRI, const MedVar &V,
                            const IntegerArgumentLayout &Layout, int Depth) {
  if (Depth > ::neverd::limits::ir::
                  kMedABIPassSupportResolveIndirectTargetArgIdxDepthLimit ||
      V.isConst())
    return std::nullopt;

  int DefIdx = -1;
  for (int J = FromIdx - 1; J >= 0; --J) {
    const auto &O = Blk.Ops[J];
    if (O.Output.Kind == V.Kind && O.Output.Id == V.Id &&
        O.Output.SSAVer == V.SSAVer && O.Output.RegOff == V.RegOff) {
      DefIdx = J;
      break;
    }
  }
  if (DefIdx < 0) {
    if (V.Kind != MedVar::Reg && V.Kind != MedVar::Param)
      return std::nullopt;
    int ArgIdx = Layout.registerIndex(V.RegOff);
    return ArgIdx >= 0 ? std::optional<int>(ArgIdx) : std::nullopt;
  }

  const MedOp &Def = Blk.Ops[DefIdx];
  switch (Def.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    if (Def.NumInputs < 1)
      return std::nullopt;
    // Entry live-ins are represented by a self-copy.  Treat that as the
    // provenance root instead of recursing through the identical SSA value.
    if (Def.Inputs[0].Kind == V.Kind && Def.Inputs[0].Id == V.Id &&
        Def.Inputs[0].SSAVer == V.SSAVer && Def.Inputs[0].RegOff == V.RegOff) {
      int ArgIdx = Layout.registerIndex(V.RegOff);
      return ArgIdx >= 0 ? std::optional<int>(ArgIdx) : std::nullopt;
    }
    return resolveIndirectTargetArgIdx(Blk, DefIdx, TRI, Def.Inputs[0], Layout,
                                       Depth + 1);
  case NdOp::SUBBYTES:
    return (Def.NumInputs >= 2 && Def.Inputs[1].isConst() &&
            Def.Inputs[1].ConstVal == 0)
               ? resolveIndirectTargetArgIdx(Blk, DefIdx, TRI, Def.Inputs[0],
                                             Layout, Depth + 1)
               : std::nullopt;
  case NdOp::LOAD: {
    const auto Store = reachingStore(Blk, DefIdx);
    if (!Store)
      return std::nullopt;
    return resolveIndirectTargetArgIdx(
        Blk, *Store, TRI, *safety::detail::storedValue(Blk.Ops[*Store]), Layout,
        Depth + 1);
  }
  default:
    return std::nullopt;
  }
}

bool loadsStackPointerBefore(const MedBlock &Block, size_t Index,
                             const TargetRegInfo &TRI) {
  std::set<std::tuple<MedVar::VarKind, int, int>> Loaded;
  for (size_t I = 0; I < Index && I < Block.Ops.size(); ++I) {
    const MedOp &Op = Block.Ops[I];
    const bool Loads = Op.Opcode == NdOp::LOAD;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == TRI.StackPointer &&
        Op.Output.Size >= 4 &&
        (Loads || (Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
                   Loaded.count({Op.Inputs[0].Kind, Op.Inputs[0].Id,
                                 Op.Inputs[0].SSAVer}))))
      return true;
    if (Loads && !Op.Output.isConst())
      Loaded.insert({Op.Output.Kind, Op.Output.Id, Op.Output.SSAVer});
  }
  return false;
}

// Offset of \p V relative to the function-entry stack pointer, following the SP
// definition chain through constant add/sub decrements (cdecl `push`/`sub esp`)
// and width casts.  Lets the stack-argument scan place each pushed argument at
// its true distance from the call-site SP even when successive `push`es
// retarget a moving stack pointer.  nullopt when \p V does not derive from the
// SP.
//
// SSA definitions are function-wide.  In particular, clang often computes an
// outgoing call-frame base in a predecessor and emits the STOREs and CALL in a
// successor.  Looking only in the use block loses that exact definition and
// silently drops every cdecl argument.
static bool sameDefIdentity(const MedVar &A, const MedVar &B) {
  return A.Kind == B.Kind && A.Id == B.Id && A.SSAVer == B.SSAVer &&
         A.RegOff == B.RegOff;
}

static MedDefSite findFuncDef(const MedFunc &Func, const MedVar &V) {
  MedDefSite Site;
  auto Record = [&](const MedBlock &Block, const MedOp *Op,
                    const PhiNode *Phi) {
    if (Site.Op || Site.Phi) {
      Site = {};
      Site.Ambiguous = true;
      return;
    }
    Site.Block = &Block;
    Site.Op = Op;
    Site.Phi = Phi;
  };

  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      if (sameDefIdentity(Phi.Output, V)) {
        Record(Block, nullptr, &Phi);
        if (Site.Ambiguous)
          return Site;
      }
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Size > 0 && sameDefIdentity(Op.Output, V)) {
        Record(Block, &Op, nullptr);
        if (Site.Ambiguous)
          return Site;
      }
  }
  return Site;
}

// The same sites as findFuncDef, keyed by its identity, built in one scan.
MedDefSite MedDefSiteIndex::find(const MedVar &V) {
  if (!Built) {
    for (const MedBlock &Block : Func.Blocks) {
      auto Record = [&](const MedVar &Output, const MedOp *Op,
                        const PhiNode *Phi) {
        auto [It, Inserted] = Sites.try_emplace(key(Output));
        if (Inserted)
          It->second = {&Block, Op, Phi, false};
        else
          It->second = {nullptr, nullptr, nullptr, true};
      };
      for (const PhiNode &Phi : Block.Phis)
        Record(Phi.Output, nullptr, &Phi);
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Size > 0)
          Record(Op.Output, &Op, nullptr);
    }
    Built = true;
  }
  const auto It = Sites.find(key(V));
  return It == Sites.end() ? MedDefSite{} : It->second;
}

// Unlike the heuristic argument scanner, call-boundary alias proofs may not
// accept truncation, guessed live-ins, loads, PHIs or overflowing arithmetic.
static std::optional<int64_t> authenticatedStackOffset(const MedFunc &Func,
                                                       const TargetRegInfo &TRI,
                                                       const MedVar &V,
                                                       unsigned Depth,
                                                       MedDefSiteIndex *Defs) {
  if (Depth > ::neverd::limits::ir::
                  kMedABIPassSupportAuthenticatedStackOffsetDepthLimit ||
      V.Size != TRI.PointerSize || V.isConst())
    return std::nullopt;
  const auto Site = Defs ? Defs->find(V) : findFuncDef(Func, V);
  if (Site.Ambiguous || !Site.Op || Site.Op->Output.Size != V.Size ||
      Site.Op->Output.TheArch != V.TheArch ||
      Site.Op->Output.RenameTag != V.RenameTag)
    return std::nullopt;
  const auto &Op = *Site.Op;
  if (V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer &&
      safety::detail::isAuthenticatedEntryRegisterLiveIn(Func, V))
    return 0;
  if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
    return authenticatedStackOffset(Func, TRI, Op.Inputs[0], Depth + 1, Defs);
  if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
      Op.NumInputs != 2)
    return std::nullopt;
  unsigned BaseIndex = 0;
  if (Op.Opcode == NdOp::INT_ADD && Op.Inputs[0].isConst())
    BaseIndex = 1;
  const auto &Constant = Op.Inputs[1 - BaseIndex];
  if (Constant.Size > TRI.PointerSize)
    return std::nullopt;
  auto Delta = safety::detail::signedStackConstant(Constant);
  // AArch64 stack adjustments carry narrow positive immediates. Accept only
  // those whose sign and zero extensions agree; never narrow the base pointer.
  if (!Delta ||
      (Constant.Size < TRI.PointerSize &&
       (*Delta < 0 || static_cast<uint64_t>(*Delta) != Constant.ConstVal)))
    return std::nullopt;
  auto Base = authenticatedStackOffset(Func, TRI, Op.Inputs[BaseIndex],
                                       Depth + 1, Defs);
  if (!Base || !Delta)
    return std::nullopt;
  return safety::detail::checkedStackOffset(*Base, *Delta,
                                            Op.Opcode == NdOp::INT_SUB);
}

// A constant assignment can disappear into the following join's PHI.
// Require the actual contiguous fallthrough and its value, not just an
// empty list of operations (which could also mean missing code).
static bool isFoldedConstantEdge(const MedFunc &F, size_t Index) {
  const auto &B = F.Blocks[Index];
  if (Index + 1 == F.Blocks.size() || B.Role != MedBlockRole::Machine ||
      B.isFunctionEntry(F.Entry) || B.StartAddr >= B.EndAddr ||
      B.Preds.size() != 1 || B.Succs.size() != 1 || !B.Phis.empty() ||
      !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty())
    return false;
  const auto &Join = F.Blocks[Index + 1];
  if (Join.Role != MedBlockRole::Machine || Join.StartAddr != B.EndAddr ||
      Join.Id != B.Succs.front() || Join.Preds.size() < 2 ||
      !llvm::is_contained(Join.Preds, B.Id))
    return false;
  return llvm::any_of(Join.Phis, [&](const PhiNode &Phi) {
    return llvm::any_of(Phi.Args, [&](const auto &Arg) {
      return Arg.first == B.Id && Arg.second.isConst();
    });
  });
}

bool med_calling_conv_detail::frameLocalLeaf(const MedFunc &F,
                                             const TargetRegInfo &TRI) {
  if (F.Blocks.empty())
    return false;
  // This summary never changes F. Share its definition index across all
  // store-address chains, including definitions after the stores themselves.
  MedDefSiteIndex DefSites(F);
  std::set<va_t> BlockEntries;
  for (const auto &B : F.Blocks)
    BlockEntries.insert(B.StartAddr);
  for (size_t I = 0; I < F.Blocks.size(); ++I) {
    const auto &B = F.Blocks[I];
    if (B.Ops.empty() && TRI.TheArch == Arch::X64 && isFoldedConstantEdge(F, I))
      continue;
    if (B.Ops.empty() ||
        (B.Succs.empty() && B.Ops.back().Opcode != NdOp::RETURN)) {
      return false;
    }
    for (const auto &Op : B.Ops) {
      if (isAbiRecoveryBarrier(Op) || Op.Opcode == NdOp::INDIR_BR ||
          Op.Opcode >= NdOp::_COUNT ||
          safety::detail::isAtomicMemoryAccess(Op.Opcode)) {
        return false;
      }
      if ((Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) &&
          (Op.NumInputs == 0 || !Op.Inputs[0].isConst() ||
           !BlockEntries.count(Op.Inputs[0].ConstVal))) {
        return false;
      }
      if (Op.Opcode != NdOp::STORE)
        continue;
      const auto *Address = safety::detail::memoryAddress(Op);
      const auto *Value = safety::detail::storedValue(Op);
      auto Offset =
          Address ? authenticatedStackOffset(F, TRI, *Address, 0, &DefSites)
                  : std::nullopt;
      if (!Offset || !Value || Value->Size == 0 ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          *Offset > -static_cast<int64_t>(Value->Size)) {
        return false;
      }
    }
  }
  return true;
}

std::set<va_t> findFrameLocalLeafCallees(const std::vector<MedFunc> &Funcs,
                                         Arch TheArch) {
  const auto &TRI = getTargetRegInfo(TheArch);
  std::set<va_t> Result, Seen, Duplicates;
  for (const auto &F : Funcs) {
    if (!Seen.insert(F.Entry).second)
      Duplicates.insert(F.Entry);
    if (med_calling_conv_detail::frameLocalLeaf(F, TRI))
      Result.insert(F.Entry);
  }
  for (va_t Entry : Duplicates)
    Result.erase(Entry);
  return Result;
}

static bool preservesSpillAcrossCall(const MedBlock &Blk, int CallIndex,
                                     const MedVar &Address, uint16_t Size,
                                     const AbiSpillContext &Context,
                                     int Depth) {
  if (Depth >= ::neverd::limits::ir::
                   kMedABIPassSupportPreservesSpillAcrossCallDepthLimit ||
      !Context.FrameLocalLeafCallees || Context.TRI.TheArch != Arch::AArch64)
    return false;
  auto Offset = authenticatedStackOffset(Context.Func, Context.TRI, Address);
  if (!Offset || Size == 0 || *Offset > -static_cast<int64_t>(Size))
    return false;
  // Require an explicit same-block call SP; do not guess across CFG edges.
  std::optional<int64_t> CallSP;
  for (int I = CallIndex - 1; I >= 0; --I) {
    const auto &Out = Blk.Ops[I].Output;
    if (Out.Kind == MedVar::Reg && Out.RegOff == Context.TRI.StackPointer) {
      CallSP = authenticatedStackOffset(Context.Func, Context.TRI, Out);
      break;
    }
  }
  if (!CallSP || *Offset < *CallSP)
    return false;
  const auto &Call = Blk.Ops[CallIndex];
  if (Call.NumInputs == 0)
    return false;
  const va_t Target = resolveIndirectTargetAddr(Blk, CallIndex, Call.Inputs[0],
                                                Depth + 1, &Context);
  return Target && Context.FrameLocalLeafCallees->count(Target);
}

// One step in the heuristic stack-coordinate chain. Width casts retain the
// existing ABI recovery policy; SUBBYTES only preserves that coordinate when
// it selects byte zero. Keep operand roles so subtraction is never commuted.
struct StackAddressStep {
  const MedVar *Base;
  int64_t Delta;
  bool Subtract;
};

static std::optional<StackAddressStep> parseStackAddressStep(const MedOp &Op) {
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    if (Op.NumInputs == 1)
      return StackAddressStep{&Op.Inputs[0], 0, false};
    return std::nullopt;
  case NdOp::SUBBYTES:
    if (Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
        Op.Inputs[1].ConstVal == 0)
      return StackAddressStep{&Op.Inputs[0], 0, false};
    return std::nullopt;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB: {
    if (Op.NumInputs != 2)
      return std::nullopt;
    const unsigned ConstantIndex = Op.Inputs[1].isConst() ? 1 : 0;
    const auto &Constant = Op.Inputs[ConstantIndex];
    const auto &Base = Op.Inputs[1 - ConstantIndex];
    if (!Constant.isConst() || Base.isConst() ||
        (Op.Opcode == NdOp::INT_SUB && ConstantIndex != 1))
      return std::nullopt;
    return StackAddressStep{&Base, static_cast<int64_t>(Constant.ConstVal),
                            Op.Opcode == NdOp::INT_SUB};
  }
  default:
    return std::nullopt;
  }
}

// stackPtrDelta's answer for a value: the offset, how many levels below the
// value its walk went, and whether the depth cap cut that walk short.
struct StackDeltaWalk {
  std::optional<int64_t> Delta;
  int Height = 0;
  bool Capped = false;
};

// stackPtrDelta's answers within one query, by value identity and depth. The
// depth cap makes an answer depend on the depth it was asked at; within that,
// a PHI DAG shares each answer instead of re-walking it once per path.
// Most queries hold a few answers, so the first ones stay inline.
using StackDeltaMemo =
    llvm::SmallDenseMap<std::tuple<int, int, int, uint64_t, int>,
                        StackDeltaWalk, 8>;

static StackDeltaWalk stackPtrDeltaAt(const MedFunc &Func,
                                      const TargetRegInfo &TRI, const MedVar &V,
                                      int Depth, MedDefSiteIndex *Defs,
                                      StackDeltaMemo &Memo);

std::optional<int64_t> stackPtrDelta(const MedFunc &Func,
                                     const TargetRegInfo &TRI, const MedVar &V,
                                     int Depth, MedDefSiteIndex *Defs,
                                     BinaryFormat Format,
                                     MedEntryStackOffsets *EntryOffsets) {
  StackDeltaMemo Memo;
  const auto Delta = stackPtrDeltaAt(Func, TRI, V, Depth, Defs, Memo).Delta;
  if (Delta || Depth)
    return Delta;
  // Reuse the entry-offset owner's complete loop proof when the local ABI
  // walk cannot resolve mutually dependent stack PHIs. Calls and outgoing
  // stores must share that origin instead of losing later stack arguments.
  return EntryOffsets
             ? EntryOffsets->query(V)
             : entryStackOffset(Func, V, TRI.TheArch, Format, Func.EntryKind);
}

static StackDeltaWalk stackPtrDeltaUncached(const MedFunc &Func,
                                            const TargetRegInfo &TRI,
                                            const MedVar &V, int Depth,
                                            MedDefSiteIndex *Defs,
                                            StackDeltaMemo &Memo) {
  StackDeltaWalk Walk;
  auto Below = [&](const MedVar &Next) {
    const StackDeltaWalk Step =
        stackPtrDeltaAt(Func, TRI, Next, Depth + 1, Defs, Memo);
    Walk.Height = std::max(Walk.Height, Step.Height + 1);
    Walk.Capped |= Step.Capped;
    return Step.Delta;
  };
  const MedDefSite Site = Defs ? Defs->find(V) : findFuncDef(Func, V);
  if (Site.Ambiguous)
    return Walk;
  if (Site.Phi) {
    std::optional<int64_t> Common;
    for (const auto &[Pred, Incoming] : Site.Phi->Args) {
      (void)Pred;
      if (sameDefIdentity(Incoming, V))
        continue;
      auto Delta = Below(Incoming);
      if (!Delta || (Common && *Common != *Delta))
        return Walk;
      Common = *Delta;
    }
    Walk.Delta = Common;
    return Walk;
  }
  if (!Site.Op) {
    // No function-wide definition: the live-in stack pointer is the zero
    // reference; anything else is not SP-derived.
    if (V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer)
      Walk.Delta = 0;
    return Walk;
  }
  const MedOp *Def = Site.Op;
  const MedBlock &DefBlock = *Site.Block;

  // A runtime frame is not a copy of the incoming register. Let the
  // entry-offset proof check the exact occurrence and file format, neither
  // of which belongs to this walk's definition-only cache.
  if (Def->RegistrationRoot != MedOp::RegistrationRootKind::None)
    return Walk;
  if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1) {
    const MedVar &In = Def->Inputs[0];
    // The entry stack-pointer self-copy (`COPY ESP, ESP`, the live-in marker)
    // is the zero reference; following it would recurse forever to the depth
    // cap and report the whole push chain as un-traceable, collapsing every
    // pushed argument onto slot 0.
    if (In.Kind == MedVar::Reg && In.RegOff == TRI.StackPointer &&
        In.Id == V.Id && In.SSAVer == V.SSAVer) {
      Walk.Delta = 0;
      return Walk;
    }
  }
  if (auto Step = parseStackAddressStep(*Def)) {
    if (auto Base = Below(*Step->Base))
      Walk.Delta = safety::detail::checkedStackOffset(*Base, Step->Delta,
                                                      Step->Subtract);
    return Walk;
  }
  if (Def->Opcode == NdOp::LOAD) {
    const int LoadIndex = static_cast<int>(Def - DefBlock.Ops.data());
    if (const auto Store = reachingStore(DefBlock, LoadIndex))
      Walk.Delta = Below(*safety::detail::storedValue(DefBlock.Ops[*Store]));
    return Walk;
  }
  return Walk;
}

static StackDeltaWalk stackPtrDeltaAt(const MedFunc &Func,
                                      const TargetRegInfo &TRI, const MedVar &V,
                                      int Depth, MedDefSiteIndex *Defs,
                                      StackDeltaMemo &Memo) {
  if (V.isConst())
    return {};
  if (Depth > ::neverd::limits::ir::kMedABIPassSupportStackPtrDeltaAtDepthLimit)
    return {std::nullopt, 0, /*Capped=*/true};
  // An answer no cap shaped serves any query whose walk stays under the cap,
  // so the calls of one function share their stack-pointer chains.
  if (Defs)
    if (const auto *Known = Defs->stackDelta(V, TRI.StackPointer);
        Known &&
        Depth + Known->Height <=
            ::neverd::limits::ir::kMedABIPassSupportStackPtrDeltaAtDepthLimit)
      return {Known->Delta, Known->Height, false};
  // The answer reads V only through its definition identity.
  const auto Key = std::make_tuple(static_cast<int>(V.Kind), V.Id, V.SSAVer,
                                   V.RegOff, Depth);
  if (const auto It = Memo.find(Key); It != Memo.end())
    return It->second;
  const auto Walk = stackPtrDeltaUncached(Func, TRI, V, Depth, Defs, Memo);
  Memo.try_emplace(Key, Walk);
  if (Defs && !Walk.Capped)
    Defs->rememberStackDelta(V, TRI.StackPointer, {Walk.Delta, Walk.Height});
  return Walk;
}

// Whether \p V is, or derives from (through copies, width casts and a constant
// add/sub), a frame register -- the stack OR frame pointer.  Unlike
// stackPtrDelta this also accepts frame-pointer (x29) relative addresses, which
// clang -O0 uses for stack buffers once the frame is large enough.  Used to
// confirm an AArch64 indirect-call x8 value is a genuine stack buffer pointer
// (the sret result slot, `add x8, sp/fp, #k`) rather than an unrelated scratch
// value, so the hidden sret-buffer argument is recovered only for real
// indirect-sret call sites.
bool derivesFromFrameReg(const MedBlock &Blk, const TargetRegInfo &TRI,
                         const MedVar &V, int Depth) {
  if (Depth > ::neverd::limits::ir::
                  kMedABIPassSupportDerivesFromFrameRegDepthLimit ||
      V.isConst())
    return false;
  if (V.Kind == MedVar::Reg && TRI.isFrameReg(V.RegOff))
    return true;
  const MedOp *Def = nullptr;
  for (const auto &Op : Blk.Ops)
    if (Op.Output.Kind == V.Kind && Op.Output.Id == V.Id &&
        Op.Output.SSAVer == V.SSAVer && Op.Output.RegOff == V.RegOff) {
      Def = &Op;
      break;
    }
  if (!Def)
    return false;
  auto Step = parseStackAddressStep(*Def);
  return Step && derivesFromFrameReg(Blk, TRI, *Step->Base, Depth + 1);
}

// Identifies an SSA stack-pointer value (Id, version, register offset).
static SpOffsetKey spOffsetKey(const MedVar &V) {
  return {V.Id, V.SSAVer, V.RegOff};
}

// A common suffix of pushes can follow a split argument setup. The absolute
// ESP before the split may itself be loop-carried. Walk all arms in lockstep
// and publish only their shared SSA base, never a path-specific SP. The
// ordinary address walk can then position stores on either arm from that base.
static void mapEqualPushBases(const MedFunc &Func, const MedDefSite &Join,
                              const TargetRegInfo &TRI, int64_t Off,
                              std::map<SpOffsetKey, int64_t> &Map, int Depth,
                              MedDefSiteIndex *Defs) {
  size_t Work = limits::kMaxCallSetupStackProofWork;
  llvm::SmallVector<const MedVar *, 4> Arms;
  auto Expand = [&](const MedDefSite &Site) {
    const auto &Phi = *Site.Phi;
    if (Phi.Args.size() < 2 || Phi.Args.size() > Work || Phi.ExceptionalEntry ||
        !Site.Block || !Site.Block->ExceptionalPreds.empty() ||
        Site.Block->Preds.size() != Phi.Args.size())
      return false;
    Work -= Phi.Args.size();
    llvm::SmallDenseSet<int, 4> Preds;
    for (int Id : Site.Block->Preds)
      if (Id < 0 || !Preds.insert(Id).second)
        return false;
    for (const auto &[Id, Value] : Phi.Args) {
      if (Id < 0 || !Preds.erase(Id))
        return false;
      Arms.push_back(&Value);
    }
    return true;
  };
  if (!Expand(Join))
    return;
  auto IsSP = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer &&
           V.Size == TRI.PointerSize;
  };
  llvm::SmallVector<const MedVar *, 4> Earlier;
  while (++Depth <=
         limits::ir::kMedABIPassSupportBuildCallSpOffsetsDepthLimit) {
    if (Arms.empty() || Arms.size() > Work ||
        llvm::any_of(Arms, [&](const MedVar *V) { return !IsSP(*V); }))
      return;
    if (llvm::all_of(Arms,
                     [&](const MedVar *V) { return *V == *Arms.front(); })) {
      Map.emplace(spOffsetKey(*Arms.front()), Off);
      return;
    }
    // Several cases can share one push after a nested join. Expand that
    // join at the same depth; advance only when all paths have a word push.
    Earlier.clear();
    for (size_t I = 0; I < Arms.size(); ++I) {
      if (!Work || !IsSP(*Arms[I]))
        return;
      --Work;
      const auto Site =
          Defs ? Defs->find(*Arms[I]) : findFuncDef(Func, *Arms[I]);
      if (Site.Ambiguous)
        return;
      if (Site.Phi) {
        if (!Expand(Site))
          return;
        continue;
      }
      const MedOp *Op = Site.Op;
      if (!Op || Op->Dead || Op->Opcode != NdOp::INT_SUB ||
          Op->NumInputs != 2 || !IsSP(Op->Output) || !Op->Inputs[1].isConst() ||
          Op->Inputs[1].ConstVal != TRI.PointerSize)
        return;
      Earlier.push_back(&Op->Inputs[0]);
    }
    Arms.swap(Earlier);
    auto Next = safety::detail::checkedStackOffset(Off, TRI.PointerSize, false);
    if (!Next)
      return;
    Off = *Next;
  }
}

// Records, for each stack-pointer value on the call-site SP's definition chain,
// its byte offset *above* the call SP (call SP = 0, each earlier `push`'s SP
// one slot higher). Copies, width casts and byte-zero SUBBYTES keep the
// offset; a `sub`/`add` of a constant shifts it. Used to place pushed
// arguments relative to the call SP when the absolute entry-relative delta is
// unavailable (a post-loop push chain whose SP threads a loop-carried PHI,
// where the chain round-trips ESP<->RSP and never reaches the entry SP as a
// constant).
void buildCallSpOffsets(const MedFunc &Func, const TargetRegInfo &TRI,
                        const MedVar &V, int64_t Off,
                        std::map<SpOffsetKey, int64_t> &Map, int Depth,
                        MedDefSiteIndex *Defs) {
  if (Depth > ::neverd::limits::ir::
                  kMedABIPassSupportBuildCallSpOffsetsDepthLimit ||
      V.isConst())
    return;
  if (!Map.emplace(spOffsetKey(V), Off).second)
    return; // already visited (e.g. the entry SP self-copy)
  const MedDefSite Site = Defs ? Defs->find(V) : findFuncDef(Func, V);
  if (Site.Ambiguous)
    return;
  // A PHI may merge different deltas. Only cross it on proof of equality.
  if (Site.Phi) {
    if (TRI.TheArch == Arch::X86 && V.Kind == MedVar::Reg &&
        V.RegOff == TRI.StackPointer && V.Size == TRI.PointerSize)
      mapEqualPushBases(Func, Site, TRI, Off, Map, Depth, Defs);
    return;
  }
  const MedOp *Def = Site.Op;
  if (!Def)
    return;
  auto Step = parseStackAddressStep(*Def);
  if (!Step)
    return;
  // Walk from the result to its base by reversing the operation, without
  // negating a possibly minimum signed displacement.
  auto BaseOffset =
      safety::detail::checkedStackOffset(Off, Step->Delta, !Step->Subtract);
  if (BaseOffset)
    buildCallSpOffsets(Func, TRI, *Step->Base, *BaseOffset, Map, Depth + 1,
                       Defs);
}

// Offset of store-address \p V above the call SP, resolved against the call
// SP's offset map.  Follows \p V's definition chain (offset-preserving casts,
// and constant add/sub) until it reaches a value on the call SP chain.  nullopt
// when the address is not stack-pointer derived.
std::optional<int64_t> relStackOff(const MedFunc &Func,
                                   const TargetRegInfo &TRI, const MedVar &V,
                                   const std::map<SpOffsetKey, int64_t> &Map,
                                   int Depth, MedDefSiteIndex *Defs) {
  if (Depth > ::neverd::limits::ir::kMedABIPassSupportRelStackOffDepthLimit ||
      V.isConst())
    return std::nullopt;
  if (auto It = Map.find(spOffsetKey(V)); It != Map.end())
    return It->second;
  const MedDefSite Site = Defs ? Defs->find(V) : findFuncDef(Func, V);
  if (Site.Ambiguous)
    return std::nullopt;
  if (Site.Phi) {
    std::optional<int64_t> Common;
    for (const auto &[Pred, Incoming] : Site.Phi->Args) {
      (void)Pred;
      auto Rel = relStackOff(Func, TRI, Incoming, Map, Depth + 1, Defs);
      if (!Rel || (Common && *Common != *Rel))
        return std::nullopt;
      Common = *Rel;
    }
    return Common;
  }
  const MedOp *Def = Site.Op;
  if (!Def)
    return std::nullopt;
  auto Step = parseStackAddressStep(*Def);
  if (!Step)
    return std::nullopt;
  auto Base = relStackOff(Func, TRI, *Step->Base, Map, Depth + 1, Defs);
  if (!Base)
    return std::nullopt;
  return safety::detail::checkedStackOffset(*Base, Step->Delta, Step->Subtract);
}

bool addressedBelowItsStackPointer(const MedFunc &Func,
                                   const TargetRegInfo &TRI, MedVar Address,
                                   MedDefSiteIndex *Defs) {
  int64_t Displacement = 0;
  for (int Depth = 0;
       Depth <= ::neverd::limits::ir::kMedABIPassSupportRelStackOffDepthLimit;
       ++Depth) {
    if (Address.isConst())
      return false;
    if (Address.Kind == MedVar::Reg && Address.RegOff == TRI.StackPointer)
      return Displacement < 0;
    const MedDefSite Site =
        Defs ? Defs->find(Address) : findFuncDef(Func, Address);
    if (Site.Ambiguous || Site.Phi || !Site.Op)
      return false;
    const auto Step = parseStackAddressStep(*Site.Op);
    if (!Step)
      return false;
    const auto Next = safety::detail::checkedStackOffset(
        Displacement, Step->Delta, Step->Subtract);
    if (!Next)
      return false;
    Displacement = *Next;
    Address = *Step->Base;
  }
  return false;
}

std::pair<va_t, va_t> RelocationSymbolIndex::kernelLogData() const {
  if (!LogData)
    LogData = x86LinuxLogData(Img);
  return *LogData;
}

const RelocationEntry *RelocationSymbolIndex::at(va_t Address) const {
  if (!Named) {
    Named.emplace();
    for (size_t I = 0; I < Img.Relocations.size(); ++I)
      if (!Img.Relocations[I].SymbolName.empty())
        Named->emplace_back(Img.Relocations[I].Address, I);
    std::sort(Named->begin(), Named->end());
  }
  const auto It = std::lower_bound(Named->begin(), Named->end(),
                                   std::make_pair(Address, size_t{0}));
  return It != Named->end() && It->first == Address
             ? &Img.Relocations[It->second]
             : nullptr;
}

bool leftOnlyByCallsOnSomeWay(const MedVar &V, uint64_t Reg,
                              const ValuesLeftByCalls &Leftovers,
                              MedDefSiteIndex &DefSites) {
  std::vector<MedVar> Work{V};
  std::set<std::tuple<int, int, int, uint64_t>> Seen;
  while (!Work.empty()) {
    const MedVar Value = Work.back();
    Work.pop_back();
    if (!Seen.emplace(static_cast<int>(Value.Kind), Value.Id, Value.SSAVer,
                      Value.RegOff)
             .second)
      continue;
    if (Leftovers.containsForRegister(Value, Reg))
      return true;
    const auto Site = DefSites.find(Value);
    if (!Site.Ambiguous && Site.Phi && !Site.Phi->ExceptionalEntry)
      for (const auto &[Pred, Arm] : Site.Phi->Args)
        Work.push_back(Arm);
  }
  return false;
}

std::string relocCalleeName(const BinaryImage &Img, va_t InsnAddr,
                            const RelocationSymbolIndex *Index,
                            const RelocationEntry **Matched) {
  // The branch relocation sits at the instruction's displacement field: at
  // the instruction address itself for AArch64/ARM `bl` (the imm is in the
  // opcode word), but one byte in for x86 `call rel32` (the 0xE8 opcode
  // precedes the 4-byte displacement).  Accept both so a relocatable-object
  // external call is named on x86 too (otherwise its placeholder-0 target
  // resolves to whatever symbol sits at VA 0 — e.g. the function itself,
  // lifting a libc call into a bogus self-recursion).  The first such
  // relocation in the image's order names it.
  const RelocationEntry *Rel = nullptr;
  if (Index) {
    const RelocationEntry *At = Index->at(InsnAddr);
    const RelocationEntry *After = Index->at(InsnAddr + 1);
    Rel = !At || (After && After < At) ? After : At;
  } else {
    for (const auto &Candidate : Img.Relocations)
      if ((Candidate.Address == InsnAddr ||
           Candidate.Address == InsnAddr + 1) &&
          !Candidate.SymbolName.empty()) {
        Rel = &Candidate;
        break;
      }
  }
  if (Matched)
    *Matched = Rel;
  if (!Rel)
    return {};
  llvm::StringRef Name = stripLeadingUnderscores(Rel->SymbolName);
  if (libc::isKnownFunction(Name))
    return Name.str();
  return Rel->SymbolName;
}

// The value an argument-register-defining op contributes to its slot: the
// source of a copy, or — for a sub-register sync that narrows the register's
// own wider value (`EDI := low32(RDI)` emitted after a 64-bit write) — that
// wider value, so a struct or other wide argument keeps its high bits instead
// of the truncated sub-register view.  Otherwise the op's output itself.
static MedVar argRegSourceValue(const MedOp &Op) {
  if (Op.Opcode == NdOp::COPY && Op.NumInputs >= 1)
    return Op.Inputs[0];
  if (Op.Opcode == NdOp::SUBBYTES && Op.OriginSeq < 0 && Op.NumInputs >= 2 &&
      Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 0 &&
      Op.Inputs[0].Kind == MedVar::Reg &&
      Op.Inputs[0].RegOff == Op.Output.RegOff &&
      Op.Inputs[0].Size > Op.Output.Size)
    return Op.Inputs[0];
  return Op.Output;
}

// Resolve synthetic low-register observations back to the whole argument the
// register holds: its nearest write, where that writes the same source.  SSA
// syncs a low register where an instruction reads it, so the write may be an
// earlier instruction's (`lea rdi, [rip + s]` before `mov ebx, edi`).
// Multiple sibling aliases may intervene, but a real partial write or a call
// ends the proof. Source identity includes constant provenance and owner as
// well as the exact register/temporary SSA occurrence; a temporary the block
// copies a value into stands for that value (`lea` computes the address into
// one, copies it to the register and syncs the low bytes from it).
int wholeArgRegWriteInBlock(const MedBlock &Blk, int J,
                            const TargetRegInfo &TRI,
                            const IntegerArgumentLayout &Layout) {
  const MedOp &Op = Blk.Ops[J];
  // SSA may seed both Xn and Wn when different paths consume different
  // widths. Their order is not a sequence of architectural writes. Keep
  // the full incoming value, but never look past an actual Wn definition
  // (including MOV Wn, Wn, which clears the upper half).
  const auto IsEntryView = [](const MedOp &View) {
    return View.OriginSeq < 0 && View.Output.SSAVer == 0 &&
           View.NumInputs == 1 &&
           med_calling_conv_detail::isEntryLiveInCopy(View, View.Output.RegOff);
  };
  if (Op.Output.TheArch == Arch::AArch64 && Op.Output.Size == 4 &&
      IsEntryView(Op) && Layout.registerIndex(Op.Output.RegOff) >= 0) {
    for (int K = J - 1; K >= 0; --K) {
      const MedOp &Seed = Blk.Ops[K];
      if (!IsEntryView(Seed))
        break;
      if (Seed.Output.RegOff == Op.Output.RegOff && Seed.Output.Size == 8)
        return K;
    }
  }
  // A synthetic low view can already be folded to COPY DL, imm8.
  // Only the defining instruction and its own constant views may
  // intervene. An actual byte write, even of the same low bits, is
  // not evidence for passing the earlier whole word.
  if (Op.Opcode == NdOp::COPY && Op.OriginSeq < 0 &&
      Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
      Op.Output.Size < TRI.FullRegWidth && Op.NumInputs == 1 &&
      Op.Inputs[0].isConst() &&
      (Op.Output.TheArch == Arch::X86 || Op.Output.TheArch == Arch::X64) &&
      Layout.registerIndex(Op.Output.RegOff) >= 0) {
    for (int K = J - 1; K >= 0; --K) {
      const auto &W = Blk.Ops[K];
      if (W.Addr != Op.Addr || W.Opcode != NdOp::COPY || W.NumInputs != 1 ||
          !W.Inputs[0].isConst() || W.Output.Kind != MedVar::Reg ||
          W.Output.RegOff != Op.Output.RegOff)
        break;
      if (W.OriginSeq < 0 && W.Output.Size < TRI.FullRegWidth)
        continue;
      const auto Mask = llvm::maskTrailingOnes<uint64_t>(Op.Output.Size * 8);
      if (W.Output.Size == TRI.FullRegWidth &&
          W.Inputs[0].Size == W.Output.Size &&
          (W.Inputs[0].ConstVal & Mask) == (Op.Inputs[0].ConstVal & Mask))
        return K;
      break;
    }
    return -1;
  }
  // Only a sub-register sync whose source is not the register itself needs the
  // sibling lookup; everything else (a plain copy, or `subpiece(Xn, 0)`) is
  // already resolved by argRegSourceValue.
  if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs < 2 ||
      !Op.Inputs[1].isConst() || Op.Inputs[1].ConstVal != 0 ||
      Op.Output.Kind != MedVar::Reg ||
      (Op.Inputs[0].Kind == MedVar::Reg &&
       Op.Inputs[0].RegOff == Op.Output.RegOff))
    return -1;
  const MedVar &Src = Op.Inputs[0];
  const int ArgIdx = Layout.registerIndex(Op.Output.RegOff);
  if (Op.OriginSeq >= 0 || Src.Size <= Op.Output.Size || ArgIdx < 0)
    return -1;
  auto matches = [](const MedVar &Candidate, const MedVar &Value) {
    return sameAddressValue(Candidate, Value) &&
           (!Value.isConst() ||
            (Candidate.ConstVal == Value.ConstVal &&
             Candidate.Provenance == Value.Provenance &&
             Candidate.AddressOwnerVA == Value.AddressOwnerVA));
  };
  // The value \p V holds where the block copied one into it before the sync.
  auto valueOf = [&](const MedVar &V) -> const MedVar & {
    if (!V.isConst())
      for (int K = J - 1; K >= 0; --K) {
        const MedOp &D = Blk.Ops[K];
        if (D.Opcode == NdOp::COPY && D.NumInputs == 1 &&
            sameAddressValue(D.Output, V))
          return D.Inputs[0];
      }
    return V;
  };
  auto sameSource = [&](const MedVar &Candidate) {
    return matches(Candidate, Src) || matches(valueOf(Candidate), valueOf(Src));
  };
  const uint64_t Register = Layout.Registers[ArgIdx];
  for (int K = J - 1; K >= 0; --K) {
    const MedOp &W = Blk.Ops[K];
    if (isAbiRecoveryBarrier(W, /*RegistersOnly=*/true))
      break;
    if (W.Output.Kind != MedVar::Reg || W.Output.Size == 0)
      continue;
    const bool Overlaps = W.Output.RegOff < Register + TRI.FullRegWidth &&
                          W.Output.RegOff + W.Output.Size > Register;
    if (!Overlaps)
      continue;
    // Several synthetic aliases can follow the same full-register write.
    // They are observations, not successive writes of narrower arguments.
    if (W.Opcode == NdOp::SUBBYTES && W.OriginSeq < 0 && W.NumInputs == 2 &&
        W.Output.RegOff == Register && W.Output.Size < Src.Size &&
        W.Inputs[1].isConst() && W.Inputs[1].ConstVal == 0 &&
        sameSource(W.Inputs[0]))
      continue;
    if (W.Opcode == NdOp::COPY && W.Output.RegOff == Register &&
        W.Output.Size == Src.Size && W.NumInputs == 1 &&
        sameSource(W.Inputs[0]))
      return K;
    break;
  }
  return -1;
}

namespace {
/// The value \p V names before \p Before in \p Blk, past the block's copies,
/// and the operation that defines it there, if any.
std::pair<MedVar, const MedOp *> pastBlockCopies(const MedBlock &Blk, MedVar V,
                                                 int Before) {
  for (int Depth = 0;
       Depth <= ::neverd::limits::ir::
                    kMedABIPassSupportResolveIndirectTargetArgIdxDepthLimit;
       ++Depth) {
    int J = Before - 1;
    while (J >= 0 &&
           !(Blk.Ops[J].Output.Kind == V.Kind && Blk.Ops[J].Output.Id == V.Id &&
             Blk.Ops[J].Output.SSAVer == V.SSAVer))
      --J;
    if (J < 0)
      break;
    const MedOp &Def = Blk.Ops[J];
    // An entry live-in is its own copy.
    if (Def.Opcode != NdOp::COPY || Def.NumInputs < 1 || Def.Inputs[0] == V)
      return {V, &Def};
    V = Def.Inputs[0];
    Before = J;
  }
  return {V, nullptr};
}

/// The address \p Blk loads \p Target, the target of the call at
/// \p CallIdx, from, past the block's copies, or none where the block does
/// not load it.
std::optional<MedVar> targetLoadAddress(const MedBlock &Blk, int CallIdx,
                                        const MedVar &Target) {
  const MedOp *Load = pastBlockCopies(Blk, Target, CallIdx).second;
  if (!Load || Load->Opcode != NdOp::LOAD || Load->NumInputs < 1 ||
      Load->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load->MemoryOrdering != NdMemoryOrdering::None)
    return std::nullopt;
  const MedVar Address =
      pastBlockCopies(Blk, Load->Inputs[0],
                      static_cast<int>(Load - Blk.Ops.data()))
          .first;
  if (Address.isConst())
    return std::nullopt;
  return Address;
}
} // namespace

bool callsThroughContext(const MedBlock &Blk, int CallIdx, const MedVar &Target,
                         const MedVar &Context) {
  const std::optional<MedVar> Address = targetLoadAddress(Blk, CallIdx, Target);
  return Address && *Address == pastBlockCopies(Blk, Context, CallIdx).first;
}

bool callsThroughFuncValue(const MedBlock &Block, size_t CallIdx,
                           uint64_t Context, const MedFunc *Func) {
  if (CallIdx >= Block.Ops.size() || Block.Ops[CallIdx].NumInputs < 1)
    return false;
  for (size_t J = CallIdx; J-- > 0;) {
    const MedVar &Out = Block.Ops[J].Output;
    if (Out.Kind != MedVar::Reg || Out.RegOff != Context)
      continue;
    return Out.Size >= 8 &&
           callsThroughContext(Block, static_cast<int>(CallIdx),
                               Block.Ops[CallIdx].Inputs[0], Out);
  }
  if (!Func)
    return false;
  // The block sets the register nowhere before the call.  It holds what the
  // one block that leads here left in it, and so on back, where nothing on
  // the way joins another value into it or calls.
  const std::optional<MedVar> Address = targetLoadAddress(
      Block, static_cast<int>(CallIdx), Block.Ops[CallIdx].Inputs[0]);
  if (!Address)
    return false;
  const auto Sets = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == Context;
  };
  const MedBlock *At = &Block;
  size_t Before = CallIdx;
  for (unsigned Hops = 0;
       Hops <= static_cast<unsigned>(
                   ::neverd::limits::ir::
                       kMedABIPassSupportResolveIndirectTargetArgIdxDepthLimit);
       ++Hops) {
    for (size_t J = Before; J-- > 0;) {
      const MedOp &Op = At->Ops[J];
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        return false;
      if (!Sets(Op.Output))
        continue;
      return Op.Output.Size >= 8 &&
             (*Address == Op.Output ||
              *Address ==
                  pastBlockCopies(*At, Op.Output, static_cast<int>(J) + 1)
                      .first);
    }
    if (llvm::any_of(At->Phis,
                     [&](const PhiNode &Phi) { return Sets(Phi.Output); }) ||
        At->Preds.size() != 1 || !At->ExceptionalPreds.empty())
      return false;
    const int Pred = At->Preds.front();
    const auto Found = llvm::find_if(
        Func->Blocks, [&](const MedBlock &B) { return B.Id == Pred; });
    if (Found == Func->Blocks.end() || &*Found == At)
      return false;
    At = &*Found;
    Before = At->Ops.size();
  }
  return false;
}

bool goIndirectCallTakesGoRegisters(const BinaryImage &Img, const MedFunc &Func,
                                    const MedBlock &Block, size_t CallIdx) {
  if (CallIdx >= Block.Ops.size() ||
      Block.Ops[CallIdx].Opcode != NdOp::INDIR_CALL ||
      !Img.ExceptionMetadata.GoModule ||
      !Img.ExceptionMetadata.GoModule->RegisterArguments ||
      !isGoCode(Img, Func.Entry))
    return false;
  if (usesGoRegisterArguments(Img, Func.Entry))
    return Block.Ops[CallIdx].RegisterContract ==
           CallRegisterContract::GoInternal;
  const std::optional<uint64_t> Context = goClosureContextRegister(Img.Arch);
  return Context && callsThroughFuncValue(Block, CallIdx, *Context, &Func);
}

bool goIndirectCallTakesStackArguments(const BinaryImage &Img,
                                       const MedFunc &Func,
                                       const MedBlock &Block, size_t CallIdx) {
  if (CallIdx >= Block.Ops.size() ||
      Block.Ops[CallIdx].Opcode != NdOp::INDIR_CALL ||
      !Img.ExceptionMetadata.GoModule ||
      !Img.ExceptionMetadata.GoModule->StackArguments ||
      !isGoCode(Img, Func.Entry))
    return false;
  if (Func.ChecksGoStack)
    return true;
  const std::optional<uint64_t> Context = goClosureContextRegister(Img.Arch);
  return Context && callsThroughFuncValue(Block, CallIdx, *Context, &Func);
}

bool isEntryValueOf(const MedFunc &Func, const MedVar &V, uint64_t Reg,
                    MedDefSiteIndex &Definitions) {
  if (V.RegOff != Reg)
    return false;
  if (V.Kind == MedVar::Param)
    return true;
  if (V.Kind != MedVar::Reg)
    return false;
  if (V.SSAVer < 0 || isEntryLiveInValue(Func, V, Reg))
    return true;
  const MedDefSite Site = Definitions.find(V);
  return V.SSAVer == 0 && !Site.Op && !Site.Phi && !Site.Ambiguous;
}

const PhiNode *MedDefSiteIndex::argumentPhi(const MedVar &V) {
  if (!ArgumentPhis) {
    // The entry-value check normally already looked up this register.
    // A unique definition of the same width needs no second index.
    if (Built && V.Kind == MedVar::Reg) {
      const auto Site = find(V);
      if (!Site.Ambiguous)
        return Site.Phi && Site.Phi->Output.Size == V.Size ? Site.Phi : nullptr;
    }
    ArgumentPhis = std::make_unique<PhiMap>();
    for (const MedBlock &Block : Func.Blocks)
      for (const PhiNode &Phi : Block.Phis)
        ArgumentPhis->try_emplace(argumentKey(Phi.Output), &Phi);
  }
  return ArgumentPhis->lookup(argumentKey(V));
}

bool setOnEveryWay(const MedFunc &Func, const MedVar &V,
                   const ValuesLeftByCalls &LeftByCalls,
                   MedDefSiteIndex &Definitions) {
  auto unset = [&](const MedVar &Value) {
    if (Value.Kind == MedVar::Unspecified || LeftByCalls.contains(Value))
      return true;
    return Value.Kind == MedVar::Reg &&
           llvm::none_of(Func.Params,
                         [&](const MedVar &Param) {
                           return Param.RegOff == Value.RegOff;
                         }) &&
           isEntryValueOf(Func, Value, Value.RegOff, Definitions);
  };
  llvm::SmallDenseSet<MedDefSiteIndex::ArgumentKey, 4> Seen;
  llvm::SmallVector<MedVar, 8> Work{V};
  while (!Work.empty()) {
    const MedVar Value = Work.pop_back_val();
    if (unset(Value))
      return false;
    if (Value.Kind != MedVar::Reg && Value.Kind != MedVar::Temp)
      continue;
    if (!Seen.insert(MedDefSiteIndex::argumentKey(Value)).second)
      continue;
    if (const auto *Phi = Definitions.argumentPhi(Value)) {
      for (const auto &Arm : Phi->Args)
        Work.push_back(Arm.second);
      if (Phi->ExceptionalEntry)
        Work.push_back(*Phi->ExceptionalEntry);
    }
  }
  return true;
}

bool isScalarValue(const MedVar &V, MedDefSiteIndex &Definitions) {
  if (V.Size <= sizeof(double))
    return true;
  const MedDefSite Site = Definitions.find(V);
  return !Site.Ambiguous && Site.Op && Site.Op->Opcode == NdOp::INT_ZEXT &&
         Site.Op->NumInputs >= 1 && Site.Op->Inputs[0].Size <= sizeof(double);
}

MedVar argRegSourceValueInBlock(const MedBlock &Blk, int J,
                                const TargetRegInfo &TRI,
                                const IntegerArgumentLayout &Layout) {
  if (const int Whole = wholeArgRegWriteInBlock(Blk, J, TRI, Layout);
      Whole >= 0)
    return Blk.Ops[Blk.Ops[J].Opcode == NdOp::COPY ? Whole : J].Inputs[0];
  return argRegSourceValue(Blk.Ops[J]);
}

const PhiNode *selectAuthoritativeArgPhi(const MedFunc &Func,
                                         const MedBlock &Block,
                                         const TargetRegInfo &TRI, int ArgIdx,
                                         const IntegerArgumentLayout &Layout) {
  // AArch64 may carry both Wn and Xn PHIs for one ABI argument.  Ordinarily the
  // full-width view is authoritative, but a wide alias synthesized only by a
  // loop back-edge is undef on the first iteration.  Prefer a PHI whose value
  // is genuinely defined on every function-entry edge, then prefer width.
  auto entryEdgesSeeded = [&](const PhiNode &Phi) {
    for (const auto &A : Phi.Args) {
      const MedBlock *Pred = nullptr;
      for (const auto &B : Func.Blocks)
        if (B.Id == A.first) {
          Pred = &B;
          break;
        }
      if (!Pred)
        return false;
      if (!Pred->Preds.empty())
        continue;
      if (A.second.isConst())
        continue;

      bool Defined = false;
      for (const auto &P : Pred->Phis)
        if (P.Output.Id == A.second.Id && P.Output.SSAVer == A.second.SSAVer) {
          Defined = true;
          break;
        }
      if (!Defined)
        for (const auto &O : Pred->Ops)
          if (O.Output.Id == A.second.Id &&
              O.Output.SSAVer == A.second.SSAVer && O.Output.Size > 0) {
            Defined = true;
            break;
          }
      if (!Defined)
        for (const auto &P : Func.Params)
          if ((A.second.Kind == MedVar::Reg ||
               A.second.Kind == MedVar::Param) &&
              P.RegOff == A.second.RegOff && P.Size == A.second.Size) {
            Defined = true;
            break;
          }
      if (!Defined)
        return false;
    }
    return true; // no undef value on a function-entry predecessor
  };

  const PhiNode *Best = nullptr;
  bool BestSeeded = false;
  for (const auto &Phi : Block.Phis) {
    if (Phi.Output.Kind != MedVar::Reg ||
        Layout.registerIndex(Phi.Output.RegOff) != ArgIdx)
      continue;
    const bool PhiSeeded = entryEdgesSeeded(Phi);
    if (!Best ||
        (PhiSeeded != BestSeeded ? PhiSeeded
                                 : Phi.Output.Size > Best->Output.Size)) {
      Best = &Phi;
      BestSeeded = PhiSeeded;
    }
  }
  return Best;
}

const PhiNode *argPhiReachingCall(const MedFunc &Func, const MedBlock &Block,
                                  int CallIdx, const TargetRegInfo &TRI,
                                  int ArgIdx,
                                  const IntegerArgumentLayout &Layout,
                                  BinaryFormat Format) {
  if (ArgIdx < 0 || ArgIdx >= static_cast<int>(Layout.Registers.size()))
    return nullptr;
  const uint64_t ArgReg = Layout.Registers[ArgIdx];
  const auto ArgBytes = TRI.integerRegisterWordBytes();
  auto writesArgument = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size > 0 &&
           Layout.registerIndex(V.RegOff) == ArgIdx;
  };
  const int End = std::min(CallIdx, static_cast<int>(Block.Ops.size()));
  for (int J = 0; J < End; ++J) {
    const MedOp &Op = Block.Ops[J];
    if (writesArgument(Op.Output) ||
        llvm::any_of(Op.IntrinsicOutputs, writesArgument) ||
        callClobbersRegister(Op, ArgReg, ArgBytes, TRI, Format))
      return nullptr;
  }
  return selectAuthoritativeArgPhi(Func, Block, TRI, ArgIdx, Layout);
}

// The nearest write to argument register \p ArgIdx before \p UpTo in \p B, or
// what the nearest call that may change the register left there (\p Left).  In
// the call's own block another barrier to call-setup recovery (an intrinsic
// not proven to keep the setup) ends the search there, as the caller's
// in-block scan stops at it.
static std::optional<MedVar>
argRegValueBefore(const MedFunc &Func, const TargetRegInfo &TRI, Arch TheArch,
                  const MedBlock &B, int UpTo, int ArgIdx,
                  const IntegerArgumentLayout &Layout, BinaryFormat Format,
                  bool &Left, bool CallBlock) {
  const uint64_t ArgReg =
      ArgIdx >= 0 && ArgIdx < static_cast<int>(Layout.Registers.size())
          ? Layout.Registers[ArgIdx]
          : 0;
  for (int J = UpTo - 1; J >= 0; --J) {
    const auto &Op = B.Ops[J];
    if (Op.Output.Kind == MedVar::Reg && Op.Output.Size > 0 &&
        Layout.registerIndex(Op.Output.RegOff) == ArgIdx)
      return argRegSourceValueInBlock(B, J, TRI, Layout);
    for (const MedVar &Aux : Op.IntrinsicOutputs)
      if (Aux.Kind == MedVar::Reg && Aux.Size > 0 &&
          Layout.registerIndex(Aux.RegOff) == ArgIdx)
        return Aux;
    if (ArgReg)
      if (auto Value = valueLeftByCall(
              Func, Op, ArgReg, TRI.integerRegisterWordBytes(), TRI, Format)) {
        Left = true;
        return Value;
      }
    if (CallBlock && Op.Opcode == NdOp::INTRINSIC &&
        endsCallArgumentSetup(Op, /*RegistersOnly=*/true) &&
        !(TheArch == Arch::X86 && Format == BinaryFormat::ELF &&
          i386KeepsSetup(Op, ArgReg)))
      return std::nullopt;
  }
  return std::nullopt;
}

// Value reaching argument register \p ArgIdx at the call in (\p BlockId,
// \p OpIdx), found by walking the CFG backwards into predecessor blocks: the
// nearest write to that argument register, then a block PHI for it.  Returns
// the reaching value or nullopt when the register is never set on any path to
// the call.  Recovers a register argument materialised in a block that
// *dominates* the call rather than the call's own block — e.g. a loop-invariant
// count set before a vectorised loop whose predicated branches push the call
// downstream, which the in-block and in-block-PHI scans (call block only)
// cannot see.
//
// When \p AllowUnknownLiveIn is set the caller has bounded this index to the
// callee's arity, so a parameter register with no reaching definition is the
// incoming argument of a forwarder and is recovered as a live-in even when it
// is not yet a recorded parameter of the function.
std::optional<MedVar>
findReachingArgReg(const MedFunc &Func, const TargetRegInfo &TRI, Arch TheArch,
                   int BlockId, int ArgIdx, const IntegerArgumentLayout &Layout,
                   bool AllowUnknownLiveIn, bool *FromLiveIn, bool *FoundDef,
                   int CallIdx, BinaryFormat Format,
                   const MedBlockIdIndex *Blocks) {
  std::optional<MedBlockIdIndex> OwnBlocks;
  const MedBlockIdIndex &ById = Blocks ? *Blocks : OwnBlocks.emplace(Func);

  const auto ArgBytes = TRI.integerRegisterWordBytes();
  auto scanOps = [&](const MedBlock &B, int UpTo, bool &Left,
                     bool CallBlock = false) {
    return argRegValueBefore(Func, TRI, TheArch, B, UpTo, ArgIdx, Layout,
                             Format, Left, CallBlock);
  };

  if (FromLiveIn)
    *FromLiveIn = false;
  if (FoundDef)
    *FoundDef = false;

  const MedBlock *LastCallBlock = ById.last(BlockId);
  if (!LastCallBlock)
    return std::nullopt;
  const MedBlock &CallBlock = *LastCallBlock;
  // The caller took a write in the call's block before its call-boundary
  // stop; whatever reaches the call also passes the call at that stop.
  if (CallIdx >= 0) {
    bool Left = false;
    if (auto V = scanOps(
            CallBlock,
            std::min(CallIdx, static_cast<int>(CallBlock.Ops.size())), Left,
            /*CallBlock=*/true)) {
      if (FoundDef)
        *FoundDef = !Left;
      return V;
    }
  }
  if (const PhiNode *Phi =
          selectAuthoritativeArgPhi(Func, CallBlock, TRI, ArgIdx, Layout)) {
    if (FoundDef)
      *FoundDef = true;
    return Phi->Output;
  }

  // A write or PHI ends a path back from the call, and so does a call that
  // may change the register, or an exception handler's entry, where the
  // unwinder leaves caller-saved registers unspecified.  The nearest write
  // on any path wins, and the incoming value does where a path reaches the
  // function's entry: only where calls end every path is the value theirs.
  std::optional<MedVar> FirstLeft;
  bool ReachedEntry = false;
  std::set<int> Visited{BlockId};
  std::vector<int> Work;
  auto continuePaths = [&](const MedBlock &B) {
    if (B.isRuntimeEntry() && !FirstLeft)
      FirstLeft = MedVar::makeUnspecified(ArgBytes, TheArch);
    if (B.Preds.empty() && !B.isRuntimeEntry())
      ReachedEntry = true;
    Work.insert(Work.end(), B.Preds.begin(), B.Preds.end());
  };
  continuePaths(CallBlock);
  while (!Work.empty()) {
    int BId = Work.back();
    Work.pop_back();
    if (!Visited.insert(BId).second)
      continue;
    const MedBlock *Pred = ById.last(BId);
    if (!Pred)
      continue;
    const MedBlock &B = *Pred;
    bool Left = false;
    if (auto V = scanOps(B, static_cast<int>(B.Ops.size()), Left)) {
      if (!Left) {
        if (FoundDef)
          *FoundDef = true;
        return V;
      }
      if (!FirstLeft)
        FirstLeft = V;
      continue;
    }
    if (const PhiNode *Phi =
            selectAuthoritativeArgPhi(Func, B, TRI, ArgIdx, Layout)) {
      if (FoundDef)
        *FoundDef = true;
      return Phi->Output;
    }
    continuePaths(B);
  }
  if (FirstLeft && !ReachedEntry)
    return FirstLeft;

  // No in-function definition reaches the call: the value is the live-in
  // (incoming parameter), as when a caller forwards its own argument straight
  // to the callee (`return callee(a)`), leaving no write for the scans to find.
  // Recover it only when this argument register is a real parameter of the
  // current function, so an uninitialised caller-saved register is never
  // invented as an argument.
  llvm::ArrayRef<uint64_t> ParamRegs = Layout.Registers;
  if (ArgIdx >= 0 && ArgIdx < static_cast<int>(ParamRegs.size())) {
    uint64_t Reg = ParamRegs[ArgIdx];
    for (const auto &P : Func.Params)
      if ((P.Kind == MedVar::Reg || P.Kind == MedVar::Param) &&
          P.RegOff == Reg) {
        // The parameter itself, named by its register as a promoted
        // forwarder parameter is: no register variable of this function
        // need hold the incoming value, so a register id would name another
        // value.
        MedVar V;
        V.Kind = MedVar::Param;
        V.Id = -1;
        V.RegOff = Reg;
        V.SSAVer = 0;
        V.Size = P.Size > 0 ? P.Size : ArgBytes;
        V.TheArch = TheArch;
        return V;
      }
    if (AllowUnknownLiveIn) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.RegOff = Reg;
      V.SSAVer = 0;
      V.Size = ArgBytes;
      V.TheArch = TheArch;
      if (FromLiveIn)
        *FromLiveIn = true;
      return V;
    }
  }
  return std::nullopt;
}

bool reachesOnEveryWay(const MedFunc &Func, const TargetRegInfo &TRI,
                       Arch TheArch, const MedVar &V, int BlockId, int CallIdx,
                       int ArgIdx, const IntegerArgumentLayout &Layout,
                       BinaryFormat Format, const MedBlockIdIndex &Blocks) {
  // A way back that meets the call's own block again passes the call.
  std::set<int> FromTheirEnd;
  std::vector<std::pair<int, bool>> Pending{{BlockId, true}};
  while (!Pending.empty()) {
    const auto [Id, BeforeCall] = Pending.back();
    Pending.pop_back();
    const MedBlock *B = Blocks.last(Id);
    if (!B)
      return false;
    const int End = static_cast<int>(B->Ops.size());
    bool Left = false;
    if (const auto Set = argRegValueBefore(
            Func, TRI, TheArch, *B, BeforeCall ? std::min(CallIdx, End) : End,
            ArgIdx, Layout, Format, Left, BeforeCall)) {
      if (Left || *Set != V)
        return false;
      continue;
    }
    // A published alternate entry can bypass all ordinary predecessors.
    // Only an explicit write after that entry can supply the register.
    if (B->isRuntimeEntry() || Func.ModuleAnalysisRoots.contains(B->StartAddr))
      return false;
    if (const PhiNode *Phi =
            selectAuthoritativeArgPhi(Func, *B, TRI, ArgIdx, Layout)) {
      if (Phi->Output != V)
        return false;
      continue;
    }
    if (B->Preds.empty())
      return false;
    for (const int Pred : B->Preds)
      if (FromTheirEnd.insert(Pred).second)
        Pending.emplace_back(Pred, false);
  }
  return true;
}

std::optional<MedVar> uniquePredNonNullGuard(const MedFunc &Func,
                                             const MedBlock &Blk) {
  auto blockById = [&](int Id) -> const MedBlock * {
    for (const auto &B : Func.Blocks)
      if (B.Id == Id)
        return &B;
    return nullptr;
  };
  auto uniquePred = [&](const MedBlock &B) -> const MedBlock * {
    const MedBlock *Found = nullptr;
    for (int PredId : B.Preds) {
      const MedBlock *Cand = blockById(PredId);
      if (!Cand)
        continue;
      if (Found)
        return nullptr;
      Found = Cand;
    }
    return Found;
  };
  auto lastPointerTest = [&](const MedBlock &Pred) -> std::optional<MedVar> {
    const MedVar *Best = nullptr;
    for (const auto &Op : Pred.Ops) {
      if (Op.Opcode == NdOp::LOAD && Op.Output.Size >= 4 &&
          !Op.Output.isConst())
        Best = &Op.Output;
      if (Op.Opcode == NdOp::INT_AND && Op.NumInputs >= 2 &&
          Op.Inputs[0].Size >= 4 && !Op.Inputs[0].isConst() &&
          Op.Inputs[0].Kind == Op.Inputs[1].Kind &&
          Op.Inputs[0].Id == Op.Inputs[1].Id &&
          Op.Inputs[0].SSAVer == Op.Inputs[1].SSAVer)
        Best = &Op.Inputs[0];
      if ((Op.Opcode == NdOp::INT_EQUAL || Op.Opcode == NdOp::INT_NOTEQUAL) &&
          Op.NumInputs >= 2) {
        const MedVar *Tested = nullptr;
        if (Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 0)
          Tested = &Op.Inputs[0];
        else if (Op.Inputs[0].isConst() && Op.Inputs[0].ConstVal == 0)
          Tested = &Op.Inputs[1];
        if (Tested && Tested->Size >= 4 && !Tested->isConst())
          Best = Tested;
      }
    }
    if (Best)
      return *Best;
    return std::nullopt;
  };
  const MedBlock *Cur = uniquePred(Blk);
  if (!Cur) {
    const MedBlock *CondPred = nullptr;
    for (int PredId : Blk.Preds) {
      const MedBlock *Cand = blockById(PredId);
      if (!Cand || Cand->Ops.empty() ||
          Cand->Ops.back().Opcode != NdOp::COND_BR)
        continue;
      if (CondPred) {
        CondPred = nullptr;
        break;
      }
      CondPred = Cand;
    }
    Cur = CondPred;
  }
  for (unsigned I = 0; I < 8 && Cur; ++I) {
    if (Cur->Ops.empty() || Cur->Ops.back().Opcode != NdOp::COND_BR ||
        Cur->Ops.back().NumInputs < 2) {
      Cur = uniquePred(*Cur);
      continue;
    }
    const MedOp &Term = Cur->Ops.back();
    MedVar Cond = Term.Inputs[0].isConst() ? Term.Inputs[1] : Term.Inputs[0];
    auto defInPred = [&](const MedVar &V) -> const MedOp * {
      const MedOp *Def = nullptr;
      for (const auto &Op : Cur->Ops) {
        if (Op.Output.Kind == V.Kind && Op.Output.Id == V.Id &&
            Op.Output.SSAVer == V.SSAVer && Op.Output.RegOff == V.RegOff)
          Def = &Op;
      }
      return Def;
    };
    std::set<std::tuple<int, int, int, uint64_t>> Seen;
    for (unsigned Depth = 0;
         Depth < ::neverd::limits::ir::
                     kMedABIPassSupportUniquePredNonNullGuardDepthLimit;
         ++Depth) {
      if (!Seen.insert({static_cast<int>(Cond.Kind), Cond.Id, Cond.SSAVer,
                        Cond.RegOff})
               .second)
        break;
      const MedOp *Def = defInPred(Cond);
      if (!Def) {
        if (Cond.Size >= 4 && !Cond.isConst())
          return Cond;
        break;
      }
      if (Def->Opcode == NdOp::BOOL_NOT && Def->NumInputs >= 1) {
        Cond = Def->Inputs[0];
        continue;
      }
      if ((Def->Opcode == NdOp::INT_EQUAL ||
           Def->Opcode == NdOp::INT_NOTEQUAL) &&
          Def->NumInputs >= 2) {
        const MedVar *Tested = nullptr;
        if (Def->Inputs[1].isConst() && Def->Inputs[1].ConstVal == 0)
          Tested = &Def->Inputs[0];
        else if (Def->Inputs[0].isConst() && Def->Inputs[0].ConstVal == 0)
          Tested = &Def->Inputs[1];
        if (Tested && Tested->Size >= 4 && !Tested->isConst())
          return *Tested;
        break;
      }
      if (Def->Opcode == NdOp::INT_AND && Def->NumInputs >= 2 &&
          Def->Inputs[0].Size >= 4 && !Def->Inputs[0].isConst() &&
          Def->Inputs[0].Kind == Def->Inputs[1].Kind &&
          Def->Inputs[0].Id == Def->Inputs[1].Id &&
          Def->Inputs[0].SSAVer == Def->Inputs[1].SSAVer)
        return Def->Inputs[0];
      if ((Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT ||
           Def->Opcode == NdOp::INT_SEXT) &&
          Def->NumInputs >= 1) {
        Cond = Def->Inputs[0];
        continue;
      }
      if (Def->Opcode == NdOp::LOAD && Def->Output.Size >= 4)
        return Def->Output;
      if (Def->Output.Size >= 4 && !Def->Output.isConst())
        return Def->Output;
      break;
    }
    if (auto Fallback = lastPointerTest(*Cur))
      return Fallback;
    Cur = uniquePred(*Cur);
  }
  return std::nullopt;
}

} // namespace neverd
