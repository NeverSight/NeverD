//===- LowToMedCallReturnWideInt.cpp - Wide integer call returns ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Models wide integer call returns carried across register pairs.
///
//===----------------------------------------------------------------------===//

#include "LowToMedCallReturnDetail.h"

#include "neverd/ir/RegistrationState.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/ARM/ARMCallObservations.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/support/GraphCycles.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

void LowToMedConverter::modelKnownWideCallReturns(
    MedFunc &Func, llvm::ArrayRef<va_t> LinuxWideSites) {
  const bool HaveDirect = I64Callees && !I64Callees->empty();
  const bool HaveIndirect = I64IndirectSites && !I64IndirectSites->empty();
  const bool KernelX64 = TargetArch == Arch::X64;
  if (KernelX64 && LinuxWideSites.empty())
    return;
  const bool KernelI386 =
      TargetArch == Arch::X86 && LinuxCalls && !LinuxCalls->Pairs.empty();
  if (!HaveDirect && !HaveIndirect && !KernelI386 && LinuxWideSites.empty())
    return;
  const auto &TRI = getTargetRegInfo(TargetArch);
  const uint64_t LoReg = TRI.IntReturnReg;
  const uint64_t HiReg =
      KernelX64 ? secondIntegerResultRegister(TRI) : TRI.IntReturnReg2;
  // A 32-bit target's 64-bit result, or the AVR's 32-bit one in two pairs.
  if ((!KernelX64 && TRI.integerReturnWordBytes() != 4 && !isAVR(TargetArch)) ||
      !HiReg)
    return;
  const uint16_t Half = static_cast<uint16_t>(TRI.integerReturnWordBytes());

  // The high return register's pre-SSA variable id, shared with every other
  // EDX/R1 access so buildSsa links the call's high half into the same SSA web
  // and places the loop PHI where a threaded accumulator reuses it.
  auto HiKey = std::make_pair(HiReg, Half);
  auto HiIt = RegVarMap.find(HiKey);
  int HiId = (HiIt != RegVarMap.end()) ? HiIt->second
                                       : (RegVarMap[HiKey] = allocVarId());

  // A call site returns i64 in the pair when it is a direct CALL to a known
  // i64 callee, or an indirect INDIR_CALL flagged as a threaded i64
  // accumulator.
  auto returnsPair = [&](const MedOp &Op) -> bool {
    // On amd64 only the direct assembly helpers explicitly bound at
    // this site are pairs. An ordinary i64 still lives in RAX alone.
    if (KernelX64)
      return Op.Opcode == NdOp::CALL &&
             llvm::is_contained(LinuxWideSites, Op.Addr);
    if (Op.Opcode == NdOp::CALL)
      return Op.NumInputs >= 1 && Op.Inputs[0].isConst() &&
             ((HaveDirect && I64Callees->count(Op.Inputs[0].ConstVal)) ||
              (KernelI386 && !Op.SourceCallHint &&
               (!UserPrototypeCallees ||
                !UserPrototypeCallees->count(Op.Inputs[0].ConstVal)) &&
               LinuxCalls->Pairs.contains(Op.Inputs[0].ConstVal)));
    if (Op.Opcode == NdOp::INDIR_CALL)
      return (HaveIndirect && I64IndirectSites->count(Op.Addr)) ||
             llvm::is_contained(LinuxWideSites, Op.Addr);
    return false;
  };

  for (auto &Blk : Func.Blocks) {
    for (size_t OI = 0; OI < Blk.Ops.size(); ++OI) {
      auto &Op = Blk.Ops[OI];
      if (!returnsPair(Op))
        continue;
      if (Op.Output.Kind != MedVar::Reg || Op.Output.RegOff != LoReg)
        continue;

      // Re-target the call to a fresh double-word temp, then SUBBYTES its
      // low/high halves into the two return registers.  Pre-SSA (SSAVer 0):
      // buildSsa versions these and inserts the high-half loop PHI on its own,
      // so a threaded `acc = f(acc, ...)` carries both halves around the loop.
      MedVar OrigLo = Op.Output; // the low return register (EAX / R0)
      MedVar Tv;
      Tv.Kind = MedVar::Temp;
      Tv.TheArch = TargetArch;
      Tv.Id = allocVarId();
      Tv.SSAVer = 0;
      Tv.Size = static_cast<uint16_t>(2 * Half);
      Op.Output = Tv;

      MedOp LoOp;
      LoOp.Opcode = NdOp::SUBBYTES;
      LoOp.Addr = Op.Addr;
      LoOp.Output = OrigLo;
      LoOp.Output.SSAVer = 0;
      LoOp.addInput(Tv);
      LoOp.addInput(MedVar::makeConst(TRI.integerReturnWordOffset(0), Half));

      MedVar HiVar;
      HiVar.Kind = MedVar::Reg;
      HiVar.TheArch = TargetArch;
      HiVar.RegOff = HiReg;
      HiVar.Id = HiId;
      HiVar.SSAVer = 0;
      HiVar.Size = Half;
      MedOp HiOp;
      HiOp.Opcode = NdOp::SUBBYTES;
      HiOp.Addr = Op.Addr;
      HiOp.Output = HiVar;
      HiOp.addInput(Tv);
      HiOp.addInput(MedVar::makeConst(TRI.integerReturnWordOffset(1), Half));

      Blk.Ops.insert(Blk.Ops.begin() + OI + 1, {LoOp, HiOp});
      OI += 2;
    }
  }
}

std::set<va_t> integerHighWordReads(const LowFunc &F,
                                    const TargetRegInfo &TRI) {
  std::set<va_t> Reads;
  const uint64_t High = TRI.IntReturnReg2;
  for (const LowBlock &Block : F.Blocks)
    for (const LowOp &Op : Block.Ops)
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].isReg() &&
            Op.Inputs[I].Offset < High + TRI.integerReturnWordBytes() &&
            High < Op.Inputs[I].Offset + Op.Inputs[I].Size)
          Reads.insert(Op.Addr);
  return Reads;
}

std::set<va_t> callsWithoutPairResult(
    Arch TheArch, const LowFunc &Low, const MedFunc &Func,
    llvm::function_ref<std::optional<bool>(const LowOp &)> TakesHigh) {
  // Elsewhere the lift renames the registers of a call (SPARC and Xtensa
  // windows), or splits a word over two of them (AVR).
  if (Low.Entry != Func.Entry ||
      (TheArch != Arch::ARM && TheArch != Arch::X86 && TheArch != Arch::M68K &&
       !isMIPSO32(TheArch) && (!isPowerPC(TheArch) || isPowerPC64(TheArch)) &&
       !isRISCV32(TheArch)))
    return {};
  return unreadPairResultSites(TheArch, Low, TakesHigh);
}

// A common i386 unsigned comparison spills or moves the low result and
// keeps EDX until a shared CMP/SBB. A high-word PHI alone is not evidence:
// the low operand on this edge must be the call result, and the borrow
// of that comparison must feed the arithmetic on the merged high word.
static bool comparesJoinedPair(const MedBlock &Join, int From,
                               const MedVar &SavedLow, uint64_t HiReg) {
  if (Join.Preds.size() != 2 || !Join.ExceptionalPreds.empty())
    return false;
  const MedVar *Low = nullptr, *High = nullptr;
  for (const auto &Phi : Join.Phis) {
    if (Phi.Output.Kind != MedVar::Reg || Phi.Output.Size != SavedLow.Size)
      continue;
    for (const auto &[Pred, Value] : Phi.Args) {
      if (Pred != From)
        continue;
      if (Value == SavedLow)
        Low = &Phi.Output;
      if (Phi.Output.RegOff == HiReg && Value.Kind == MedVar::Reg &&
          Value.RegOff == HiReg)
        High = &Phi.Output;
    }
  }
  if (!Low || !High)
    return false;
  const MedVar *Borrow = nullptr;
  for (const MedOp &Op : Join.Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      return false;
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
      if (Op.Inputs[0] == *Low)
        Low = &Op.Output;
      if (Op.Inputs[0] == *High)
        High = &Op.Output;
    } else if (Op.Opcode == NdOp::INT_LESS && Op.NumInputs == 2 &&
               Op.Inputs[1] == *Low) {
      Borrow = &Op.Output;
    } else if (Borrow && Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
               Op.Inputs[0] == *Borrow) {
      Borrow = &Op.Output;
    } else if (Borrow && Op.Opcode == NdOp::INT_CARRY && Op.NumInputs == 2 &&
               Op.Inputs[0] == *High && Op.Inputs[1] == *Borrow) {
      return true;
    }
  }
  return false;
}

void modelCallWideIntReturn(MedFunc &Func, Arch TheArch,
                            const std::set<va_t> *ForceI64Callees) {
  modelCallWideIntReturn(Func, TheArch, ForceI64Callees, nullptr);
}

void modelCallWideIntReturn(MedFunc &Func, Arch TheArch,
                            const std::set<va_t> *ForceI64Callees,
                            const LowFunc *SourceLow, bool RegisterArguments) {
  lowtomed_detail::modelCallWideIntReturn(
      Func, TheArch, ForceI64Callees, SourceLow, nullptr, RegisterArguments);
}

void lowtomed_detail::modelCallWideIntReturn(
    MedFunc &Func, Arch TheArch, const std::set<va_t> *ForceI64Callees,
    const LowFunc *SourceLow, const X86LinuxCalls *LinuxCalls,
    bool RegisterArguments) {
  const auto &TRI = getTargetRegInfo(TheArch);
  // Only 32-bit targets that return a 64-bit integer in a register pair (i386
  // EDX:EAX, ARM32 R1:R0), and the AVR, which returns a 32-bit one in two
  // register pairs (r25:r24 above r23:r22).  The lifter did not model a call as
  // defining the high-half register (IntReturnReg2), so a post-call read of the
  // high half resolves to the pre-call (clobbered) value and the result's upper
  // 32 bits are lost.  Mirrors modelCallFPReturn for the integer register pair.
  if ((TRI.integerReturnWordBytes() != 4 && !isAVR(TheArch)) ||
      TRI.IntReturnReg2 == 0)
    return;
  const uint64_t LoReg = TRI.IntReturnReg;
  const uint64_t HiReg = TRI.IntReturnReg2;
  const uint16_t Half = TRI.integerReturnWordBytes();

  // A direct call to a callee proven to return i64 is remodeled
  // unconditionally: its high half may be consumed purely as the next call's
  // argument, which the straight-line/loop-carried scan below cannot see (call
  // arguments are not yet recovered at this stage).  callee return-type
  // inference is the reliable signal there.
  auto callForced = [&](const MedOp &O) -> bool {
    return ForceI64Callees && O.Opcode == NdOp::CALL && O.NumInputs >= 1 &&
           O.Inputs[0].isConst() &&
           ForceI64Callees->count(O.Inputs[0].ConstVal);
  };
  bool HasForced = false;
  if (ForceI64Callees)
    for (const auto &B : Func.Blocks)
      for (const auto &O : B.Ops)
        if (callForced(O)) {
          HasForced = true;
          break;
        }

  // After propagation a saved argument can be named R1 or EDX again. Only a
  // physical read at the consuming instruction proves a new high half.
  std::optional<std::set<va_t>> HighReads;
  const auto readsHigh = [&](va_t At) {
    if (!ForceI64Callees || !SourceLow ||
        (TheArch != Arch::ARM && TheArch != Arch::X86))
      return true;
    if (!HighReads)
      HighReads.emplace(integerHighWordReads(*SourceLow, TRI));
    return HighReads->contains(At);
  };
  std::optional<std::set<va_t>> WithoutPair;
  // A byte write such as SETNE DL reads EDX to preserve its upper
  // bytes. Only a consumer of those bytes is evidence for a high result.
  // Settle demand once, and only for functions with such a candidate.
  std::optional<MedByteDemand> Demand;
  size_t Count = 0;
  bool Exceptional = false;
  const auto ReadsKeptBytes = [&](const MedOp &Read) {
    if (TheArch != Arch::X86 || Func.SkippedSSA || Read.NumInputs != 2 ||
        Read.Output.Kind != MedVar::Temp || Read.Inputs[0].Size != Half ||
        !Read.Inputs[1].isConst() || medReadsInputsWhole(Read))
      return true;
    const bool Mask = Read.Opcode == NdOp::INT_AND &&
                      (Read.Inputs[1].ConstVal == UINT32_C(0xffffff00) ||
                       Read.Inputs[1].ConstVal == UINT32_C(0xffff0000));
    if (!Mask && (Read.Opcode != NdOp::SUBBYTES || !Read.Inputs[1].ConstVal))
      return true;
    if (!Demand) {
      // This is a caller-side observation, not a liveness decision.
      // An unused alias of the merge isn't a physical high-word read.
      // Keep the original evidence when an exceptional edge can expose it.
      Demand.emplace(TRI, Exceptional).settle(Func, Count);
    }
    const auto Zero = Mask ? Demand->zeroBytes(Read.Inputs[1]) : 0;
    return (Demand->bytesRead(Read.Output) & ~Zero) != 0;
  };
  int HiId = -1;
  uint16_t HiBest = 0;
  int MaxVer = 0, MaxId = 0;
  const auto reserve = [&](const MedVar &V) {
    MaxId = std::max(MaxId, V.Id);
    MaxVer = std::max(MaxVer, V.SSAVer);
  };
  // A clobber reserves an SSA identity but is not a high-word read.
  for (const auto &C : Func.CallClobbers)
    reserve(C.Value);
  auto consider = [&](const MedVar &V) {
    if (V.Kind == MedVar::Reg && V.RegOff == HiReg && V.Size > HiBest) {
      HiBest = V.Size;
      HiId = V.Id;
    }
    reserve(V);
  };
  for (const auto &B : Func.Blocks) {
    Count += B.Ops.size() + B.Phis.size();
    Exceptional |= !B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty();
    for (const auto &Op : B.Ops) {
      consider(Op.Output);
      for (const auto &Output : Op.IntrinsicOutputs)
        reserve(Output);
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        consider(Op.Inputs[I]);
    }
    for (const auto &Phi : B.Phis) {
      consider(Phi.Output);
      for (const auto &A : Phi.Args)
        consider(A.second);
    }
  }
  if (HiId < 0 && !HasForced)
    return; // the high-half return register is never referenced
  int NextVer = MaxVer + 1;
  int NextId = MaxId + 1;
  // A forced i64 callee whose high half is consumed only as the next call's
  // argument leaves the high return register otherwise unreferenced here; give
  // it a fresh SSA id so the synthesized high-half definition is well-formed.
  if (HiId < 0)
    HiId = NextId++;

  // The rewrite below inserts operations inside blocks and rewrites PHI
  // arguments, but never changes the block list, a block's id or successors,
  // a PHI's output or the block an argument comes from. Index the block graph
  // once: finding each block by scanning all of them, for every call, made a
  // 12k-block function take hours. FirstById is the block a scan by id finds
  // first; BlocksById keeps every block of an id in order.
  std::map<int, MedBlock *> FirstById;
  std::map<int, std::vector<MedBlock *>> BlocksById;
  std::map<int, std::set<int>> SuccIdsById;
  bool UniqueIds = true;
  for (auto &B : Func.Blocks) {
    UniqueIds &= FirstById.emplace(B.Id, &B).second;
    BlocksById[B.Id].push_back(&B);
    SuccIdsById[B.Id].insert(B.Succs.begin(), B.Succs.end());
  }
  // Strongly connected components of the successor graph reaches() walks
  // (ids without a block are sinks), computed on first use.
  std::map<int, size_t> ComponentOf;
  auto component = [&](int Id) -> std::optional<size_t> {
    if (ComponentOf.empty()) {
      std::map<int, size_t> Node;
      std::vector<int> Ids;
      for (const auto &[BlockId, Block] : FirstById) {
        (void)Block;
        Node.emplace(BlockId, Ids.size());
        Ids.push_back(BlockId);
      }
      std::vector<std::vector<size_t>> Succs(Ids.size());
      for (size_t I = 0; I < Ids.size(); ++I)
        for (int Succ : FirstById.at(Ids[I])->Succs)
          if (const auto It = Node.find(Succ); It != Node.end())
            Succs[I].push_back(It->second);
      const std::vector<size_t> Components = stronglyConnectedComponents(Succs);
      for (size_t I = 0; I < Ids.size(); ++I)
        ComponentOf.emplace(Ids[I], Components[I]);
    }
    const auto It = ComponentOf.find(Id);
    if (It == ComponentOf.end())
      return std::nullopt;
    return It->second;
  };

  // Whether block \p From reaches block \p To along successor edges.
  auto reaches = [&](int From, int To) {
    std::set<int> Seen;
    std::vector<int> Work{From};
    while (!Work.empty()) {
      const int Id = Work.back();
      Work.pop_back();
      if (Id == To)
        return true;
      if (!Seen.insert(Id).second)
        continue;
      if (const auto It = FirstById.find(Id); It != FirstById.end())
        Work.insert(Work.end(), It->second->Succs.begin(),
                    It->second->Succs.end());
    }
    return false;
  };
  // Whether a successor of block \p BlockId merges \p RegOff from it in a
  // PHI and leads back to it: a loop carries the register around.  A join
  // that does not, such as the exit paths after a call to `main`, merely
  // collects whatever each path left in the register.
  auto succHasRegPhi = [&](int BlockId, uint64_t RegOff) -> bool {
    const auto Succs = SuccIdsById.find(BlockId);
    if (Succs == SuccIdsById.end())
      return false;
    for (int Succ : Succs->second) {
      const auto Blocks = BlocksById.find(Succ);
      if (Blocks == BlocksById.end())
        continue;
      for (const MedBlock *B : Blocks->second) {
        bool Merges = false;
        for (const auto &Phi : B->Phis)
          if (Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == RegOff)
            for (const auto &A : Phi.Args)
              Merges |= A.first == BlockId;
        // With unique ids, BlockId's successor list is the edge reaches()
        // follows, so a successor leads back exactly when it shares
        // BlockId's component.
        if (Merges && (UniqueIds ? component(B->Id) == component(BlockId)
                                 : reaches(B->Id, BlockId)))
          return true;
      }
    }
    return false;
  };

  for (auto &Blk : Func.Blocks) {
    for (size_t OI = 0; OI < Blk.Ops.size(); ++OI) {
      auto &Op = Blk.Ops[OI];
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      // Joins after a registration cleanup may carry both scratch words.
      // They cannot turn a call with no result into an EDX:EAX return.
      if (Func.RegistrationStates && Func.RegistrationStates->Display &&
          Func.RegistrationStates->Display->NoValueCalls.count(Op.Addr))
        continue;
      if (Op.Output.Kind != MedVar::Reg || Op.Output.RegOff != LoReg ||
          ((TheArch == Arch::X86 || isAVR(TheArch)) &&
           callPreservesRegisterBytes(TheArch, Op.CallPreservedGPRs, HiReg,
                                      Half)))
        continue;
      // The linked i386 Xen call returns one word in AX. A SETcc into DL
      // can read the rest of the scratch register without claiming it as
      // another result. Do not widen this call or the module declaration.
      if (TheArch == Arch::X86 && LinuxCalls && LinuxCalls->XenTrampoline &&
          LinuxCalls->i386XenCall(Op) && !callForced(Op))
        continue;

      // The call returns i64 only when the caller consumes BOTH halves the same
      // way: both read straight-line before being redefined, or both carried to
      // a successor PHI on this edge.  Requiring one consistent mode avoids the
      // false positive where the low half is an int result and the high
      // register is merely unrelated loop-carried scratch (the low half is
      // consumed immediately while only the scratch high half reaches a loop
      // PHI).
      // Direct calls can end a block even without a landing pad. Check
      // physical reads in their unique continuation just as for an invoke.
      MedBlock *const Continuation = lowtomed_detail::straightLineContinuation(
          Func, Blk, OI, Op.Opcode == NdOp::CALL);
      std::vector<const MedOp *> Region;
      for (size_t J = OI + 1; J < Blk.Ops.size(); ++J)
        Region.push_back(&Blk.Ops[J]);
      if (Continuation)
        for (const MedOp &Nx : Continuation->Ops)
          Region.push_back(&Nx);
      bool ReadLo = false, ReadHi = false, RedefLo = false, RedefHi = false;
      const MedVar *SavedLow = nullptr;
      for (const MedOp *Next : Region) {
        if (RedefLo && RedefHi)
          break;
        const auto &Nx = *Next;
        if (Nx.Opcode == NdOp::CALL || Nx.Opcode == NdOp::INDIR_CALL) {
          // A later call owns the outgoing register state. Its loop
          // phis cannot be evidence for this call's return width.
          RedefLo = RedefHi = true;
          SavedLow = nullptr;
          break;
        }
        if (TheArch == Arch::X86 && Nx.Opcode == NdOp::COPY &&
            Nx.NumInputs == 1 && Nx.Inputs[0] == Op.Output &&
            Nx.Output.Kind == MedVar::Reg && Nx.Output.Size == Half)
          SavedLow = &Nx.Output;
        for (uint8_t I = 0; I < Nx.NumInputs; ++I) {
          const auto &In = Nx.Inputs[I];
          if (In.Kind != MedVar::Reg)
            continue;
          if (!RedefLo && In.RegOff == LoReg)
            ReadLo = true;
          if (!RedefHi && !ReadHi && In.RegOff == HiReg && readsHigh(Nx.Addr) &&
              ReadsKeptBytes(Nx))
            ReadHi = true;
        }
        if (Nx.Output.Kind == MedVar::Reg && Nx.Output.RegOff == LoReg)
          RedefLo = true;
        if (Nx.Output.Kind == MedVar::Reg && Nx.Output.RegOff == HiReg)
          RedefHi = true;
      }
      // The AVR's second carrier holds a wide result's low word, all that a
      // caller that narrows the result reads; a call clobbers it otherwise.
      const bool StraightLine = ReadHi && (ReadLo || isAVR(TheArch));
      bool JoinedPair = false;
      if (SavedLow && !ForceI64Callees && !Continuation && !ReadHi &&
          !RedefHi && Op.Opcode == NdOp::CALL && !Op.SourceCallHint &&
          UniqueIds && Blk.Succs.size() == 1 && Blk.ExceptionalSuccs.empty())
        if (auto It = FirstById.find(Blk.Succs.front());
            It != FirstById.end() && It->second != &Blk)
          JoinedPair =
              comparesJoinedPair(*It->second, Blk.Id, *SavedLow, HiReg);
      // Loop-carried only when NEITHER half is consumed straight-line: a
      // genuine i64 accumulator (`acc = f(acc)`) flows both result halves to
      // the successor PHI untouched, whereas an int-returning recursive callee
      // (`return r(n-1, acc*31+n)`) stores R0 as the result here while R1 (the
      // call argument) merely reaches a *dead* merge PHI the SSA builder leaves
      // before the return block reloads R0.  Without the `!ReadLo` guard that
      // dead-PHI pair would be misread as a wide return and split a plain `int`
      // result into R0:R1, dropping it.  (-O0 genuine i64 spills both halves =>
      // ReadLo && ReadHi => StraightLine; -O2 carried i64 reads neither here.)
      // An extra ordinary edge must not extend the loop-PHI heuristic.
      const int ExitId = Continuation && !Blk.ExceptionalSuccs.empty()
                             ? Continuation->Id
                             : Blk.Id;
      bool LoopCarried = !ReadLo && !ReadHi && !RedefLo && !RedefHi &&
                         succHasRegPhi(ExitId, LoReg) &&
                         succHasRegPhi(ExitId, HiReg);
      // Two scratch phis alone cannot widen a linked i386 word result.
      // An opaque consumer can prevent the unread proof below without
      // actually reading the high half. Keep real pair observations and
      // declarations independent of this fallback.
      if (LoopCarried && TheArch == Arch::X86 && LinuxCalls &&
          Op.Opcode == NdOp::CALL && !Op.SourceCallHint &&
          Op.IntegerCallSignature && Op.NumInputs && Op.Inputs[0].isConst()) {
        const auto Target = Op.Inputs[0].ConstVal;
        if (const auto It = LinuxCalls->Direct.find(Target);
            It != LinuxCalls->Direct.end() && It->second.Result == LoReg &&
            It->second.ResultBytes <= Half &&
            !LinuxCalls->Pairs.contains(Target) &&
            It->second.Arguments == *Op.IntegerCallSignature)
          LoopCarried = false;
      }
      // A dead merge of either register at a loop join carries no word of a
      // result. Check the original operations, before propagation can remove
      // the full overwrite or turn a copy into an apparent register use.
      // The i386 stack convention passes nothing in EDX. The pipeline asks the
      // bodies whether a function of the module's own takes an argument there.
      if (LoopCarried && SourceLow) {
        const auto takesHigh = [&](const LowOp &) -> std::optional<bool> {
          if (TheArch == Arch::X86 && !RegisterArguments)
            return false;
          return std::nullopt;
        };
        if (!WithoutPair)
          WithoutPair =
              callsWithoutPairResult(TheArch, *SourceLow, Func, takesHigh);
        LoopCarried = !WithoutPair->count(Op.Addr);
      }
      bool ForcedI64 = callForced(Op);
      if (!(StraightLine || JoinedPair || LoopCarried || ForcedI64))
        continue;
      // With ForceI64Callees this runs past copy propagation, where a read
      // of the high register can name a value the code read from another
      // register (`mov esi, edx` kept across a call, read as EDX).  A direct
      // call was decided before it, from the registers the code reads.
      if (ForceI64Callees && !ForcedI64 && Op.Opcode == NdOp::CALL &&
          Op.NumInputs >= 1 && Op.Inputs[0].isConst())
        continue;

      // Remodel: make the call produce a 64-bit temp and SUBBYTES it into the
      // low/high return registers (i386/ARM32 use two disjoint registers, so a
      // temp is needed where x86-64 would sub-piece a single wide RAX).
      // The low word already has an SSA identity. Move its definition
      // to the split, preserving all uses, including an explicit argument
      // of the next call and a value carried across multiple joins.
      const MedVar OrigLo = Op.Output;
      const int HiVer = NextVer++;
      const va_t OpAddr = Op.Addr;

      // A post-call read of the high-return register, before that register's
      // next definition, is always this call's high result: the register is
      // caller-saved (the call clobbers it), so its pre-call value cannot
      // survive.  The lifter only modeled the call as defining the LOW
      // register, so such reads still thread the stale pre-call SSA value — and
      // at -O2 clang may even keep an unrelated loop accumulator in the same
      // physical register (EDX/R1 doubling as the i64-return high half and a
      // carried `acc` half), giving those reads a DIFFERENT SSA id than the
      // call's own result.  Match by register alone (not id/version): every
      // such read is rewired onto the inserted high SUBBYTES.  The high
      // register is never a copy-propagation target (unlike the low one), so
      // this cannot capture an unrelated value.
      auto matchHiLive = [&](const MedVar &V) { return V.RegOff == HiReg; };

      MedVar Tv;
      Tv.Kind = MedVar::Temp;
      Tv.TheArch = TheArch;
      Tv.Id = NextId++;
      Tv.SSAVer = 0;
      Tv.Size = static_cast<uint16_t>(2 * Half);
      Op.Output = Tv;

      auto makeReg = [&](uint64_t RegOff, int Id, int Ver) {
        MedVar V;
        V.Kind = MedVar::Reg;
        V.TheArch = TheArch;
        V.RegOff = RegOff;
        V.Id = Id;
        V.SSAVer = Ver;
        V.Size = Half;
        return V;
      };
      MedOp LoOp;
      LoOp.Opcode = NdOp::SUBBYTES;
      LoOp.Addr = OpAddr;
      LoOp.Output = OrigLo;
      LoOp.addInput(Tv);
      LoOp.addInput(MedVar::makeConst(TRI.integerReturnWordOffset(0), Half));
      MedOp HiOp;
      HiOp.Opcode = NdOp::SUBBYTES;
      HiOp.Addr = OpAddr;
      HiOp.Output = makeReg(HiReg, HiId, HiVer);
      HiOp.addInput(Tv);
      HiOp.addInput(MedVar::makeConst(TRI.integerReturnWordOffset(1), Half));
      Blk.Ops.insert(Blk.Ops.begin() + OI + 1, {LoOp, HiOp});

      // An op that only derives a different-width VIEW of the SAME physical
      // return register from itself is a sub-register alias artifact, not a
      // genuine redefinition of the architectural value, so it must not stop
      // the rewiring of a return half:
      //   * a narrowing SUBBYTES (`mov ecx,edx` lifts to `SUBBYTES edx_view,
      //     rdx, 0`) — counting it as a redefinition drops a SECOND
      //     back-to-back read of the same half (i386/ARM32 -O3 `mov ecx,edx;
      //     mov ebx,edx`);
      //   * a widening INT_ZEXT/INT_SEXT that promotes the just-rewired
      //   Half-width
      //     return half to its own 64-bit container (`RAX = ZEXT EAX`, the
      //     lifter keeps the wide alias in sync) — counting it as a
      //     redefinition drops a LOOP-CARRIED half whose back-edge PHI then
      //     keeps the stale pre-call value (i64 accumulator threading `acc =
      //     f(acc, ...)`).
      // A real `movzx eax,al` (`EAX = ZEXT AL`) is excluded because its source
      // is a narrower sub-part (Size < Half), not the return half at its full
      // width.
      auto isAliasView = [&](const MedOp &O, uint64_t RegOff) {
        if (O.NumInputs < 1 || O.Inputs[0].Kind != MedVar::Reg ||
            O.Inputs[0].RegOff != RegOff)
          return false;
        if (O.Opcode == NdOp::SUBBYTES)
          return true;
        return (O.Opcode == NdOp::INT_ZEXT || O.Opcode == NdOp::INT_SEXT) &&
               O.Inputs[0].Size == Half && O.Output.Size > Half;
      };

      // Only the high word lacked a definition. Rewire its physical
      // reads up to a real write or a subsequent call. A saved source
      // folded back onto EDX/R1 is not a physical read of that register.
      const auto Rewire = [&](llvm::MutableArrayRef<MedOp> Ops) {
        for (auto &Next : Ops) {
          if (Next.Opcode == NdOp::CALL || Next.Opcode == NdOp::INDIR_CALL)
            return false;
          for (uint8_t I = 0; I < Next.NumInputs; ++I) {
            auto &In = Next.Inputs[I];
            if (In.Kind == MedVar::Reg && matchHiLive(In) &&
                readsHigh(Next.Addr)) {
              In.Id = HiId;
              In.SSAVer = HiVer;
            }
          }
          if (Next.Output.Kind == MedVar::Reg && Next.Output.RegOff == HiReg &&
              !isAliasView(Next, HiReg))
            return false;
        }
        return true;
      };
      const auto UpdateEdgePhis = [&](const MedBlock &From) {
        for (int Succ : From.Succs) {
          const auto Blocks = BlocksById.find(Succ);
          if (Blocks == BlocksById.end())
            continue;
          for (MedBlock *B : Blocks->second)
            for (auto &Phi : B->Phis)
              for (auto &A : Phi.Args)
                if (A.first == From.Id && A.second.Kind == MedVar::Reg &&
                    matchHiLive(A.second)) {
                  A.second.Id = HiId;
                  A.second.SSAVer = HiVer;
                }
        }
      };
      // A single-predecessor block can consume the result directly.
      // Only the original edge and its direct continuation have a
      // proved register identity for a high-word phi at a later join.
      if (Rewire(llvm::MutableArrayRef(Blk.Ops).drop_front(OI + 3))) {
        UpdateEdgePhis(Blk);
        llvm::SmallVector<int, 4> Work(Blk.Succs.begin(), Blk.Succs.end());
        std::set<int> Seen;
        while (!Work.empty()) {
          const int Id = Work.pop_back_val();
          if (!Seen.insert(Id).second)
            continue;
          const auto Found = FirstById.find(Id);
          if (Found == FirstById.end())
            continue;
          MedBlock &SB = *Found->second;
          if (SB.Preds.size() != 1 ||
              llvm::any_of(SB.Phis,
                           [&](const auto &Phi) {
                             return Phi.Output.Kind == MedVar::Reg &&
                                    Phi.Output.RegOff == HiReg;
                           }) ||
              !Rewire(SB.Ops))
            continue;
          if (&SB == Continuation)
            UpdateEdgePhis(SB);
          Work.append(SB.Succs.begin(), SB.Succs.end());
        }
      }
      OI += 2;
    }
  }
}

} // namespace neverd
