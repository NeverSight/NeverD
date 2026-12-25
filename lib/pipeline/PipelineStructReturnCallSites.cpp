//===- PipelineStructReturnCallSites.cpp - Struct return call sites ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Call-site rewriting for multi-register struct returns: materializing the
/// return fields at known call sites and remodeling tail-call forwarders.
///
//===----------------------------------------------------------------------===//

#include "PipelineCallAbiDetail.h"
#include "PipelineReturnModelingDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// Identities above every one \p MF names: an unused Id and SSA version.
std::pair<int, int> freshIdentities(const MedFunc &MF) {
  int NextId = 0, NextVer = 0;
  const auto Bump = [&](const MedVar &V) {
    NextId = std::max(NextId, V.Id + 1);
    NextVer = std::max(NextVer, V.SSAVer + 1);
  };
  for (const auto &B : MF.Blocks) {
    for (const auto &O : B.Ops) {
      Bump(O.Output);
      for (uint8_t K = 0; K < O.NumInputs; ++K)
        Bump(O.Inputs[K]);
    }
    for (const auto &Phi : B.Phis) {
      Bump(Phi.Output);
      for (const auto &A : Phi.Args)
        Bump(A.second);
    }
  }
  for (const MedCallClobber &Clobber : MF.CallClobbers) {
    Bump(Clobber.Value);
    if (Clobber.PreservedPrefixSize > 0)
      Bump(Clobber.PreservedInput);
  }
  return {NextId, NextVer};
}

/// Make \p Call, a call of \p MF, return the register record \p Fields: it
/// writes one flat temp, and the operations returned, to follow it, take
/// each field into its register.  The field in the register the call wrote
/// keeps that write's SSA name, and each view of a field register the call
/// clobbered takes the field's low bytes ahead of the field itself, which
/// stays the last write of its register (a RETURN reads it whole), so every
/// read of a result, in the block, past it or through a PHI, reads the
/// record.  A wider view keeps what the call left: no field covers it.
/// \p First receives the first field.
std::vector<MedOp> registerRecordExtracts(
    MedFunc &MF, MedOp &Call, const std::vector<MedReturnReg> &Fields,
    const TargetRegInfo &TRI, int &NextId, int &NextVer, MedVar &First) {
  uint16_t Total = 0;
  for (const auto &F : Fields)
    Total += F.Size ? F.Size : 8;
  const MedVar OrigOut = Call.Output;
  MedVar Tv;
  Tv.Kind = MedVar::Temp;
  Tv.TheArch = TRI.TheArch;
  Tv.Id = NextId++;
  Tv.SSAVer = 0;
  Tv.Size = Total;
  Call.Output = Tv;
  Call.RegisterReturnFields =
      std::make_shared<const std::vector<MedReturnReg>>(Fields);

  const auto Clobbered = [&](const MedCallClobber &Clobber,
                             const MedReturnReg &F) {
    return Clobber.CallSiteId == Call.CallSiteId &&
           Clobber.Value.Kind == MedVar::Reg &&
           Clobber.Value.RegOff == F.RegOff &&
           Clobber.Value.Size <= (F.Size ? F.Size : 8);
  };
  std::vector<MedOp> Extracts;
  std::optional<MedVar> FirstField;
  uint16_t Cum = 0;
  for (const auto &F : Fields) {
    const uint16_t Sz = F.Size ? F.Size : 8;
    MedVar Out;
    if (OrigOut.Kind == MedVar::Reg && OrigOut.RegOff == F.RegOff &&
        OrigOut.Size == Sz) {
      Out = OrigOut;
    } else {
      Out.Kind = MedVar::Reg;
      Out.TheArch = TRI.TheArch;
      Out.RegOff = F.RegOff;
      Out.Id = NextId++;
      Out.SSAVer = NextVer++;
      Out.Size = Sz;
    }
    for (const MedCallClobber &Clobber : MF.CallClobbers) {
      if (!Clobbered(Clobber, F))
        continue;
      MedOp View;
      View.Opcode = NdOp::SUBBYTES;
      View.Addr = Call.Addr;
      View.Output = Clobber.Value;
      View.addInput(Tv);
      View.addInput(MedVar::makeConst(Cum, TRI.PointerSize));
      Extracts.push_back(View);
    }
    MedOp Ex;
    Ex.Opcode = NdOp::SUBBYTES;
    Ex.Addr = Call.Addr;
    Ex.Output = Out;
    Ex.addInput(Tv);
    Ex.addInput(MedVar::makeConst(Cum, TRI.PointerSize));
    Extracts.push_back(Ex);
    if (!FirstField)
      FirstField = Out;
    Cum += Sz;
  }
  MF.CallClobbers.erase(
      std::remove_if(MF.CallClobbers.begin(), MF.CallClobbers.end(),
                     [&](const MedCallClobber &Clobber) {
                       return llvm::any_of(Fields, [&](const MedReturnReg &F) {
                         return Clobbered(Clobber, F);
                       });
                     }),
      MF.CallClobbers.end());
  First = FirstField.value_or(MedVar{});
  return Extracts;
}

// A selected SysV caller can read RAX alone, part of RDX, or both
// words at different calls of a single routine. A full pair, or
// EAX:RDX corroborated by an independent use of the second word, proposes
// a physical signature. Verify the callee's writes on every return before
// applying that signature to a narrower observation.
using RecordShapes = std::map<va_t, std::vector<MedReturnReg>>;

// A call with only its second word used still has a scalar output. Its
// RDX read must be of the value left by this call, not another definition.
bool readsSecondWord(const MedFunc &F, const MedBlock &B, const MedOp &Call,
                     const TargetRegInfo &TRI) {
  if (Call.Output.Kind != MedVar::Reg ||
      Call.Output.RegOff != TRI.IntReturnReg ||
      Call.Output.Size != TRI.PointerSize || Call.IntegerCallSignature ||
      Call.ScalarCallSignature)
    return false;
  for (const auto &Op :
       llvm::ArrayRef(B.Ops).drop_front(&Call - B.Ops.data() + 1)) {
    if (Op.Dead)
      continue;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      const auto &V = Op.Inputs[I];
      if (V.Kind == MedVar::Reg && V.RegOff == TRI.IntReturnReg2 &&
          V.Size == TRI.PointerSize)
        return llvm::any_of(F.CallClobbers, [&](const MedCallClobber &C) {
          return C.CallSiteId == Call.CallSiteId && C.Value == V;
        });
    }
  }
  return false;
}

RecordShapes verifiedELFPairs(const BinaryImage &Img, PipelineResult &Result,
                              const TargetRegInfo &TRI) {
  if (!Img.isELF() || Img.ExceptionMetadata.GoModule)
    return {};
  auto NarrowFirst = [&](llvm::ArrayRef<MedReturnReg> Fields) {
    return Fields.size() == 2 && !Fields[0].IsFP && !Fields[1].IsFP &&
           Fields[0].RegOff == TRI.IntReturnReg && Fields[0].Size == 4 &&
           Fields[1].RegOff == TRI.IntReturnReg2 &&
           Fields[1].Size == TRI.PointerSize;
  };
  struct Observation {
    bool Whole = false;
    MedFunc *Body = nullptr;
  };
  llvm::DenseMap<va_t, Observation> Observed;
  for (const auto &F : Result.MedFuncs)
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.RegisterReturnFields && Op.Opcode == NdOp::CALL &&
            Op.NumInputs && Op.Inputs[0].isConst() && !Op.SourceCallHint) {
          const auto &Fields = *Op.RegisterReturnFields;
          if (isWholeIntegerReturnPair(Fields, TRI))
            Observed[Op.Inputs[0].ConstVal].Whole = true;
          else if (NarrowFirst(Fields))
            Observed.try_emplace(Op.Inputs[0].ConstVal);
        }
  if (Observed.empty())
    return {};
  // A co-selected routine may have inherited just the caller's views.
  // Check that body directly, without overriding any declared ABI.
  for (auto &F : Result.MedFuncs)
    if (auto It = Observed.find(F.Entry); It != Observed.end()) {
      if (!F.SourceParametersBound && NarrowFirst(F.MultiReturn))
        It->second.Body = &F;
      else
        Observed.erase(It);
    }
  RecordShapes Omitted, Selected;
  for (const auto &F : Result.MedFuncs) {
    if (Observed.empty())
      break;
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops) {
        if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
            !Op.Inputs[0].isConst() || Op.SourceCallHint ||
            Op.Output.Size >= 2 * TRI.PointerSize)
          continue;
        const va_t Target = Op.Inputs[0].ConstVal;
        const auto It = Observed.find(Target);
        if (It == Observed.end() ||
            (!It->second.Whole && !readsSecondWord(F, B, Op, TRI)))
          continue;
        auto *Body = It->second.Body;
        Observed.erase(It);
        if (Result.CallUserPrototypes.count(Target) ||
            Result.CallPrototypeArguments.count(Target) ||
            !Img.isCodeAddress(Target) || Img.findImportStubAt(Target) ||
            Img.functionHasBytePatch(Target))
          continue;
        std::vector<MedReturnReg> Pair{
            {TRI.IntReturnReg, TRI.PointerSize, false},
            {TRI.IntReturnReg2, TRI.PointerSize, false}};
        if (!Body)
          Omitted.emplace(Target, std::move(Pair));
        else if (returnsStructFields(*Body, Pair, Img.Arch, Img.abiFormat(),
                                     /*PreservedArguments=*/false)) {
          Body->MultiReturn = Pair;
          Selected.emplace(Target, std::move(Pair));
        }
      }
  }
  confirmOmittedStructReturns(Img, Result, Omitted, {});
  Omitted.merge(Selected);
  return Omitted;
}

// Keep the original register views and SSA identities. Only the private
// carrier created by modelCallStructReturn and its two extracts change.
void widenPairCarrier(MedBlock &B, size_t I, const TargetRegInfo &TRI,
                      const std::vector<MedReturnReg> &Pair) {
  auto &Op = B.Ops[I];
  if (!Op.RegisterReturnFields || Op.RegisterReturnFields->size() != 2 ||
      Op.Output.Size >= 2 * TRI.PointerSize || I + 2 >= B.Ops.size())
    return;
  for (unsigned K : {0u, 1u}) {
    const auto &View = (*Op.RegisterReturnFields)[K];
    const auto &Ex = B.Ops[I + 1 + K];
    if (View.IsFP || View.RegOff != Pair[K].RegOff ||
        Ex.Opcode != NdOp::SUBBYTES || Ex.NumInputs != 2 ||
        Ex.Inputs[0] != Op.Output || !Ex.Inputs[1].isConst() ||
        Ex.Output.Kind != MedVar::Reg || Ex.Output.RegOff != View.RegOff ||
        Ex.Output.Size != View.Size || View.Size > Pair[K].Size)
      return;
  }
  Op.RegisterReturnFields =
      std::make_shared<const std::vector<MedReturnReg>>(Pair);
  Op.Output.Size = 2 * TRI.PointerSize;
  for (unsigned K : {0u, 1u}) {
    auto &Ex = B.Ops[I + 1 + K];
    Ex.Inputs[0] = Op.Output;
    Ex.Inputs[1] =
        MedVar::makeConst(TRI.integerReturnWordOffset(K), TRI.PointerSize);
  }
}

// A call remodeled from what its own caller reads (modelCallStructReturn)
// takes the record its callee returns, which holds the widest reading of
// each register among the callers (unifyRegisterRecordCalls). Its carrier
// becomes that record. Every read of the carrier, the extract of a field or
// the view of a clobbered register, read a whole field of the old carrier or
// bytes of one: it now reads them of the whole field, which a temporary
// takes out of the record, so the carrier is still read a field at a time.
// A whole integer pair is one integer, which its readers slice where they
// read it, as widenPairCarrier leaves them. A carrier read any other way is
// left as it is. \p Fresh holds identities \p F does not name yet.
void widenRecordCarrier(MedFunc &F, size_t BlockIndex, size_t OpIndex,
                        const TargetRegInfo &TRI,
                        const std::vector<MedReturnReg> &Record,
                        std::optional<std::pair<int, int>> &Fresh) {
  MedOp &Call = F.Blocks[BlockIndex].Ops[OpIndex];
  if (!Call.RegisterReturnFields ||
      Call.RegisterReturnFields->size() != Record.size())
    return;
  const std::vector<MedReturnReg> Views = *Call.RegisterReturnFields;
  std::vector<uint16_t> Was(Views.size()), Is(Views.size());
  uint16_t Before = 0, After = 0;
  bool Wider = false;
  for (size_t K = 0; K < Record.size(); ++K) {
    if (Views[K].IsFP || Record[K].IsFP ||
        Views[K].RegOff != Record[K].RegOff || Views[K].Size > Record[K].Size)
      return;
    Was[K] = Before;
    Is[K] = After;
    Before += Views[K].Size;
    After += Record[K].Size;
    Wider |= Views[K].Size < Record[K].Size;
  }
  if (!Wider)
    return;
  const MedVar Old = Call.Output;
  // The reads of the carrier: where each is, the field it reads and where
  // in the field its bytes begin.
  struct Read {
    size_t Block;
    size_t Op;
    size_t Field;
    uint16_t At;
  };
  std::vector<Read> Reads;
  for (size_t B = 0; B < F.Blocks.size(); ++B) {
    for (const PhiNode &Phi : F.Blocks[B].Phis)
      for (const auto &Arg : Phi.Args)
        if (Arg.second == Old)
          return;
    const std::vector<MedOp> &Ops = F.Blocks[B].Ops;
    for (size_t I = 0; I < Ops.size(); ++I)
      for (unsigned In = 0; In < Ops[I].NumInputs; ++In) {
        if (Ops[I].Inputs[In] != Old)
          continue;
        if (Ops[I].Opcode != NdOp::SUBBYTES || In != 0 ||
            Ops[I].NumInputs != 2 || !Ops[I].Inputs[1].isConst())
          return;
        const uint64_t At = Ops[I].Inputs[1].ConstVal;
        size_t K = 0;
        while (K < Views.size() && (At < Was[K] || At + Ops[I].Output.Size >
                                                       Was[K] + Views[K].Size))
          ++K;
        if (K == Views.size())
          return;
        Reads.push_back({B, I, K, static_cast<uint16_t>(At - Was[K])});
      }
  }
  Call.RegisterReturnFields =
      std::make_shared<const std::vector<MedReturnReg>>(Record);
  Call.Output.Size = After;
  const MedVar Carrier = Call.Output;
  if (!Fresh)
    Fresh = freshIdentities(F);
  const bool OneInteger = isWholeIntegerReturnPair(Record, TRI);
  // From the last read back, so that a temporary put before one moves none
  // still to come.
  for (const Read &Each : llvm::reverse(Reads)) {
    std::vector<MedOp> &Ops = F.Blocks[Each.Block].Ops;
    MedOp &Reader = Ops[Each.Op];
    if (OneInteger ||
        (Each.At == 0 && Reader.Output.Size == Record[Each.Field].Size)) {
      Reader.Inputs[0] = Carrier;
      Reader.Inputs[1] =
          MedVar::makeConst(Is[Each.Field] + Each.At, TRI.PointerSize);
      continue;
    }
    MedVar Whole;
    Whole.Kind = MedVar::Temp;
    Whole.TheArch = Carrier.TheArch;
    Whole.Id = Fresh->first++;
    Whole.SSAVer = 0;
    Whole.Size = Record[Each.Field].Size;
    MedOp Extract;
    Extract.Opcode = NdOp::SUBBYTES;
    Extract.Addr = Reader.Addr;
    Extract.Output = Whole;
    Extract.addInput(Carrier);
    Extract.addInput(MedVar::makeConst(Is[Each.Field], TRI.PointerSize));
    Reader.Inputs[0] = Whole;
    Reader.Inputs[1] = MedVar::makeConst(Each.At, TRI.PointerSize);
    Ops.insert(Ops.begin() + Each.Op, std::move(Extract));
  }
}

} // namespace

/// Every direct call of a function of this module whose register record is
/// proven (MedFunc::MultiReturn) returns that record, wherever its caller
/// reads the results.  modelCallStructReturn remodels only a call whose own
/// block reads them, not one whose results reach a PHI or a later block
/// (`x = c ? g(a) : h(b);`), which then read what the call clobbered.  A
/// call already remodeled writes a temp; one whose result register is no
/// field of the record is left alone, since no field defines its reads.
void materializeX64RecordCallSites(
    const BinaryImage &Img, PipelineResult &Result,
    const std::map<va_t, std::vector<MedReturnReg>> &VerifiedPairs) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  std::map<va_t, const std::vector<MedReturnReg> *> Records;
  for (const auto &[Entry, Shape] : VerifiedPairs)
    Records.emplace(Entry, &Shape);
  for (const MedFunc &MF : Result.MedFuncs)
    if (MF.MultiReturn.size() >= 2)
      Records.emplace(MF.Entry, &MF.MultiReturn);
  if (Records.empty())
    return;
  for (MedFunc &MF : Result.MedFuncs) {
    std::optional<std::pair<int, int>> Fresh;
    for (MedBlock &Blk : MF.Blocks)
      for (size_t I = 0; I < Blk.Ops.size(); ++I) {
        MedOp &Op = Blk.Ops[I];
        if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
            !Op.Inputs[0].isConst() || !Op.Output.Size)
          continue;
        const va_t Target = Op.Inputs[0].ConstVal;
        const auto It = Records.find(Target);
        if (It == Records.end())
          continue;
        if (VerifiedPairs.count(Target)) {
          if (Img.isELF()) {
            if (Op.SourceCallHint || Op.ScalarCallSignature ||
                Op.IntegerCallSignature)
              continue;
            if (Op.Output.Kind == MedVar::Temp)
              widenPairCarrier(Blk, I, TRI, *It->second);
          } else if (!hasSingleWin64WordArgument(Op))
            continue;
        }
        if (Op.Output.Kind != MedVar::Reg ||
            llvm::none_of(*It->second, [&](const MedReturnReg &F) {
              return F.RegOff == Op.Output.RegOff &&
                     (F.Size ? F.Size : 8) == Op.Output.Size;
            }))
          continue;
        if (!Fresh)
          Fresh = freshIdentities(MF);
        MedVar First;
        const std::vector<MedOp> Extracts = registerRecordExtracts(
            MF, Op, *It->second, TRI, Fresh->first, Fresh->second, First);
        Blk.Ops.insert(Blk.Ops.begin() + I + 1, Extracts.begin(),
                       Extracts.end());
        I += Extracts.size();
      }
  }
}

std::vector<InPlaceRecordCall>
inPlaceRecordCalls(const MedFunc &Caller,
                   const std::map<va_t, GPRReadWidths> &EntryReads,
                   const TargetRegInfo &TRI, BinaryFormat Format) {
  std::vector<InPlaceRecordCall> Calls;
  const llvm::ArrayRef<uint64_t> Arguments = TRI.integerParamRegs(Format);
  if (EntryReads.empty() || TRI.IntReturnRegs.size() != 2 || Arguments.empty())
    return Calls;
  const uint64_t First = TRI.IntReturnRegs[0];
  const uint64_t Second = TRI.IntReturnRegs[1];
  const auto Writes = [&](const MedOp &Op, uint64_t Register) {
    return Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
           Op.Output.RegOff < Register + TRI.PointerSize &&
           Register < Op.Output.RegOff + Op.Output.Size;
  };
  std::map<int, const MedBlock *> BlocksById;
  for (const MedBlock &Block : Caller.Blocks)
    BlocksById.emplace(Block.Id, &Block);
  for (const MedBlock &Block : Caller.Blocks)
    for (size_t At = 0; At < Block.Ops.size(); ++At) {
      const MedOp &Taker = Block.Ops[At];
      if (Taker.Opcode != NdOp::CALL || !Taker.NumInputs ||
          !Taker.Inputs[0].isConst())
        continue;
      const auto Reads = EntryReads.find(Taker.Inputs[0].ConstVal);
      if (Reads == EntryReads.end() || !Reads->second[Second / 8] ||
          Reads->second[Arguments.back() / 8])
        continue;
      // The call whose result X1 still holds there, and whether X0 does.
      const MedOp *Giver = nullptr;
      bool FirstKept = true;
      const MedBlock *Scan = &Block;
      size_t Op = At;
      for (unsigned Steps = 0;
           Scan && !Giver &&
           Steps < limits::ir::kLowToMedCallReturnStructBlocks;
           ++Steps) {
        bool Stop = false;
        while (Op > 0 && !Giver && !Stop) {
          const MedOp &Prior = Scan->Ops[--Op];
          if (Prior.Opcode == NdOp::CALL || Prior.Opcode == NdOp::INDIR_CALL)
            Giver = &Prior;
          else if (Writes(Prior, Second))
            Stop = true;
          else if (Writes(Prior, First))
            FirstKept = false;
        }
        if (Giver || Stop || Scan->Preds.size() != 1 ||
            !Scan->ExceptionalPreds.empty() || !Scan->Phis.empty())
          break;
        const auto Pred = BlocksById.find(Scan->Preds.front());
        Scan = Pred == BlocksById.end() ? nullptr : Pred->second;
        Op = Scan ? Scan->Ops.size() : 0;
      }
      if (Giver && Giver->Opcode == NdOp::CALL && Giver->NumInputs &&
          Giver->Inputs[0].isConst() && Giver->Output.Kind == MedVar::Reg &&
          Giver->Output.RegOff == First)
        Calls.push_back({Giver, FirstKept && Reads->second[First / 8] != 0});
    }
  return Calls;
}

// Materialize the multi-register return at EVERY call site to a known
// multi-register-return callee -- not only the sites whose result the caller
// reads directly (modelCallStructReturn / the StructRetCallees + body passes
// above handled those).  An unrolled loop `for (i) z = f(z);` over an
// HFA-returning f (-O2) chains each call's FP return registers (d0/d1)
// straight into the next call's FP argument registers with NO intervening
// move; the intermediate calls' results are read by no explicit op, so they
// were left as a single-register CALL whose d0/d1 fields were never
// materialized, and the following call's argument recovery (recoverCallAbi,
// below) then resolved the chained FP arguments to the stale pre-loop d0/d1
// (0) -- every iteration collapses to f(0) (cplxmul: a Julia z=z*z+c step
// degenerates to its constant c).  Re-model each such call into a flat
// aggregate temp + one SUBBYTES per field so the return registers are defined
// and the next call's argument recovery picks them up.  Run AFTER all the
// MultiReturn-setting passes and BEFORE recoverCallAbi.  AArch64 register
// returns only; only a call still producing a single register output (an
// already-remodeled call has a Temp output) is touched.  Skip tail-call
// forwarders (`CALL ret; RETURN ret` with no intervening ops): recoverCallAbi
// keys IsTailReturn off the CALL still writing the integer return register;
// remodeling them here breaks forwarded FP-arg live-in recovery and is
// redundant — Phase B (after recoverCallAbi) remodels struct-return
// forwarders to temp+SUBBYTES instead.
void materializeKnownStructReturnCallSites(const BinaryImage &Img,
                                           PipelineResult &Result) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  if (Img.Arch == Arch::X64) {
    materializeX64RecordCallSites(Img, Result,
                                  verifiedELFPairs(Img, Result, TRI));
    return;
  }
  if (Img.Arch == Arch::AArch64 && TRI.PointerSize == 8) {
    // All candidate queries precede the insertions below. Index the original
    // occurrences once; no pointer is used after call-site materialization.
    llvm::DenseMap<std::pair<const MedFunc *, uint32_t>, MedOp *> Calls;
    for (auto &Function : Result.MedFuncs)
      if (!Function.StructReturnCandidates.empty())
        for (auto &Block : Function.Blocks)
          for (auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
              Calls.try_emplace({&Function, Op.CallSiteId}, &Op);
    auto findCallSite = [&](MedFunc &MF, uint32_t SiteId) -> MedOp * {
      return Calls.lookup({&MF, SiteId});
    };
    auto isTailForwarder = [](const MedFunc &MF) {
      for (const auto &Blk : MF.Blocks)
        for (size_t I = 0; I + 1 < Blk.Ops.size(); ++I) {
          const MedOp &Call = Blk.Ops[I];
          const MedOp &Ret = Blk.Ops[I + 1];
          if (Call.Opcode == NdOp::CALL && forwardsRegisterResults(Call, Ret))
            return true;
        }
      return false;
    };
    auto candidateShape = [&](const MedStructReturnCandidate &Candidate) {
      std::vector<MedReturnReg> Shape;
      for (const MedVar &Field : Candidate.Fields) {
        MedReturnReg RR;
        RR.RegOff = Field.RegOff;
        RR.Size = Field.Size;
        RR.IsFP = TRI.isVectorReg(Field.RegOff);
        Shape.push_back(RR);
      }
      return Shape;
    };
    auto isCompleteShape = [&](const std::vector<MedReturnReg> &Shape) {
      if (Shape.size() < 2)
        return false;
      bool IsFP = Shape.front().IsFP;
      llvm::ArrayRef<uint64_t> Regs =
          IsFP ? TRI.FPReturnRegs : TRI.IntReturnRegs;
      if (Shape.size() > Regs.size())
        return false;
      for (size_t I = 0; I < Shape.size(); ++I)
        if (Shape[I].IsFP != IsFP || Shape[I].RegOff != Regs[I])
          return false;
      return true;
    };

    // A tail forwarder has no return-body writes of its own.  Complete field
    // evidence from one of its direct callers seeds its shape, after which the
    // existing forwarder propagation proves the inner callee's shape too.
    std::map<va_t, MedFunc *> ByEntry;
    for (auto &MF : Result.MedFuncs)
      ByEntry[MF.Entry] = &MF;
    for (auto &Caller : Result.MedFuncs)
      for (const MedStructReturnCandidate &Candidate :
           Caller.StructReturnCandidates) {
        MedOp *Call = findCallSite(Caller, Candidate.CallSiteId);
        // A second word read alone is no complete field evidence.
        if (!Call || Call->Opcode != NdOp::CALL || Call->NumInputs < 1 ||
            !Call->Inputs[0].isConst() || Candidate.HasUnobservedFields)
          continue;
        auto It = ByEntry.find(Call->Inputs[0].ConstVal);
        if (It == ByEntry.end() || !It->second->MultiReturn.empty() ||
            !isTailForwarder(*It->second))
          continue;
        std::vector<MedReturnReg> Shape = candidateShape(Candidate);
        if (isCompleteShape(Shape))
          It->second->MultiReturn = std::move(Shape);
      }
    propagateStructReturnForwarderShapes(Img, Result);

    std::map<va_t, std::vector<MedReturnReg>> MRByEntry;
    for (const auto &MF : Result.MedFuncs) {
      if (MF.MultiReturn.size() < 2)
        continue;
      MRByEntry[MF.Entry] = MF.MultiReturn;
    }
    // A selection omits callee definitions, not their return-register
    // effects. Confirm caller-observed register aggregates through the same
    // body reader used for their argument signatures. The call retains the
    // complete field contract even when its unused extracts disappear.
    std::map<va_t, std::vector<MedReturnReg>> OmittedShapes;
    std::set<va_t> ConflictingShapes, OmittedFirstWordObserved;
    for (auto &Caller : Result.MedFuncs)
      for (const auto &Candidate : Caller.StructReturnCandidates) {
        const MedOp *Call = findCallSite(Caller, Candidate.CallSiteId);
        if (!Call || Call->Opcode != NdOp::CALL || !Call->NumInputs ||
            !Call->Inputs[0].isConst() || Call->SourceCallHint ||
            Result.CallPrototypeArguments.count(Call->Inputs[0].ConstVal) ||
            Result.CallUserPrototypes.count(Call->Inputs[0].ConstVal) ||
            ByEntry.count(Call->Inputs[0].ConstVal))
          continue;
        auto Shape = candidateShape(Candidate);
        if (!isCompleteShape(Shape))
          continue;
        if (Shape.front().IsFP &&
            !std::all_of(Shape.begin(), Shape.end(), [&](const auto &Field) {
              return (Field.Size == 4 || Field.Size == 8) &&
                     Field.Size == Shape.front().Size;
            }))
          continue;
        // Integer aggregate fields occupy whole ABI words even when one
        // consumer observes only their low bytes, like selected definitions.
        for (auto &Field : Shape)
          if (!Field.IsFP)
            Field.Size = TRI.PointerSize;
        const va_t Target = Call->Inputs[0].ConstVal;
        if (!Candidate.HasUnobservedFields)
          OmittedFirstWordObserved.insert(Target);
        auto [It, Inserted] = OmittedShapes.emplace(Target, Shape);
        if (!Inserted &&
            !std::equal(It->second.begin(), It->second.end(), Shape.begin(),
                        Shape.end(), [](const auto &A, const auto &B) {
                          return A.RegOff == B.RegOff && A.Size == B.Size &&
                                 A.IsFP == B.IsFP;
                        }))
          ConflictingShapes.insert(Target);
      }
    // A call whose X0:X1 a later call takes where they lie gives an omitted
    // callee a record its body still proves (inPlaceRecordCalls).
    for (const MedFunc &Caller : Result.MedFuncs)
      for (const InPlaceRecordCall &Taken : inPlaceRecordCalls(
               Caller, Result.CallEntryReadGPRs.get(), TRI, Img.abiFormat())) {
        const MedOp &Giver = *Taken.Call;
        const va_t Target = Giver.Inputs[0].ConstVal;
        if (Giver.SourceCallHint || ByEntry.count(Target) ||
            Img.findImportAt(Target) ||
            Result.CallPrototypeArguments.count(Target) ||
            Result.CallUserPrototypes.count(Target))
          continue;
        const std::vector<MedReturnReg> Shape{
            {TRI.IntReturnRegs[0], TRI.PointerSize, false},
            {TRI.IntReturnRegs[1], TRI.PointerSize, false}};
        auto [It, Inserted] = OmittedShapes.emplace(Target, Shape);
        if (!Inserted &&
            !std::equal(It->second.begin(), It->second.end(), Shape.begin(),
                        Shape.end(), [](const auto &A, const auto &B) {
                          return A.RegOff == B.RegOff && A.Size == B.Size &&
                                 A.IsFP == B.IsFP;
                        }))
          ConflictingShapes.insert(Target);
        if (Taken.FirstWordRead)
          OmittedFirstWordObserved.insert(Target);
      }
    for (va_t Target : ConflictingShapes)
      OmittedShapes.erase(Target);
    confirmOmittedStructReturns(Img, Result, OmittedShapes,
                                OmittedFirstWordObserved);
    MRByEntry.insert(OmittedShapes.begin(), OmittedShapes.end());
    for (auto &Caller : Result.MedFuncs) {
      for (const MedStructReturnCandidate &Candidate :
           Caller.StructReturnCandidates) {
        MedOp *Call = findCallSite(Caller, Candidate.CallSiteId);
        if (!Call || Call->Opcode != NdOp::CALL || Call->NumInputs < 1 ||
            !Call->Inputs[0].isConst())
          continue;
        const Import *Imp = Img.findImportAt(Call->Inputs[0].ConstVal);
        if (!Imp || Candidate.HasUnobservedFields)
          continue;
        std::vector<MedReturnReg> Shape = candidateShape(Candidate);
        if (!isCompleteShape(Shape))
          continue;
        // A complete contiguous X0:X1 use is sufficient caller-side evidence
        // for an unresolved import's small integer aggregate return.  No
        // symbol whitelist can describe arbitrary dylib APIs, and leaving X1
        // as an unknown call clobber provably discards a field the caller
        // consumes.  FP aggregate imports remain restricted to the curated
        // complex-return signatures because incidental V-register reads are
        // much easier to confuse with independent scalar state.
        if (Shape.front().IsFP) {
          auto Sig =
              libc::libcArityForSymbol(Imp->Name, libc::libcVariantOf(Img));
          if (!Sig || !Sig->FpRetComplex || Shape.size() != 2)
            continue;
        }
        MRByEntry[Call->Inputs[0].ConstVal] = std::move(Shape);
      }
    }
    if (!MRByEntry.empty())
      for (auto &MF : Result.MedFuncs) {
        int NextId = 0, NextVer = 0;
        auto bump = [&](const MedVar &V) {
          NextVer = std::max(NextVer, V.SSAVer + 1);
          NextId = std::max(NextId, V.Id + 1);
        };
        for (const auto &B : MF.Blocks) {
          for (const auto &Op : B.Ops) {
            bump(Op.Output);
            for (uint8_t I = 0; I < Op.NumInputs; ++I)
              bump(Op.Inputs[I]);
          }
          for (const auto &Phi : B.Phis) {
            bump(Phi.Output);
            for (const auto &A : Phi.Args)
              bump(A.second);
          }
        }
        for (const MedCallClobber &Clobber : MF.CallClobbers) {
          bump(Clobber.Value);
          if (Clobber.PreservedPrefixSize > 0)
            bump(Clobber.PreservedInput);
        }
        for (const MedStructReturnCandidate &Candidate :
             MF.StructReturnCandidates)
          for (const MedVar &Field : Candidate.Fields)
            bump(Field);

        std::set<uint32_t> MaterializedSites;
        for (auto &Blk : MF.Blocks) {
          for (size_t OI = 0; OI < Blk.Ops.size(); ++OI) {
            auto &Op = Blk.Ops[OI];
            if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
                !Op.Inputs[0].isConst())
              continue;
            // Tail-call forwarder: leave CALL on the integer return register
            // until recoverCallAbi + Phase B (see block comment above).
            if (OI + 1 < Blk.Ops.size() &&
                Blk.Ops[OI + 1].Opcode == NdOp::RETURN)
              continue;
            // A non-register result already remodeled as a wide value
            // must not be replaced. The callee can also have no default
            // integer output; in that case require this call's own complete
            // floating aggregate candidate, not just agreement at another site.
            auto It = MRByEntry.find(Op.Inputs[0].ConstVal);
            if (It == MRByEntry.end())
              continue;
            const MedStructReturnCandidate *Candidate = nullptr;
            for (const MedStructReturnCandidate &C : MF.StructReturnCandidates)
              if (C.CallSiteId == Op.CallSiteId) {
                Candidate = &C;
                break;
              }
            if (Op.Output.Kind != MedVar::Reg &&
                (Op.Output.Size || !Candidate ||
                 Candidate->HasUnobservedFields || !It->second.front().IsFP ||
                 !std::equal(It->second.begin(), It->second.end(),
                             Candidate->Fields.begin(), Candidate->Fields.end(),
                             [](const MedReturnReg &A, const MedVar &B) {
                               return A.RegOff == B.RegOff && A.Size == B.Size;
                             })))
              continue;
            uint32_t SiteId = Op.CallSiteId;
            va_t CallAddr = Op.Addr;
            const auto &Fields = It->second;
            uint16_t Total = 0;
            for (const auto &F : Fields)
              Total += F.Size;
            MedVar OrigOut = Op.Output;
            MedVar Tv;
            Tv.Kind = MedVar::Temp;
            Tv.TheArch = Arch::AArch64;
            Tv.Id = NextId++;
            Tv.SSAVer = 0;
            Tv.Size = Total;
            Op.Output = Tv;
            Op.RegisterReturnFields =
                std::make_shared<const std::vector<MedReturnReg>>(Fields);
            std::vector<MedOp> Extracts;
            uint16_t Cum = 0;
            for (const auto &F : Fields) {
              MedVar Out;
              if (F.RegOff == OrigOut.RegOff) {
                Out = OrigOut;
              } else {
                const MedVar *Exact = nullptr;
                if (Candidate)
                  for (const MedVar &Field : Candidate->Fields)
                    if (Field.RegOff == F.RegOff) {
                      Exact = &Field;
                      break;
                    }
                if (!Exact)
                  for (const MedCallClobber &Clobber : MF.CallClobbers)
                    if (Clobber.CallSiteId == Op.CallSiteId &&
                        Clobber.Value.RegOff == F.RegOff &&
                        (!Exact || Clobber.Value.Size == F.Size)) {
                      Exact = &Clobber.Value;
                      if (Exact->Size == F.Size)
                        break;
                    }
                if (Exact)
                  Out = *Exact;
                else {
                  Out.Kind = MedVar::Reg;
                  Out.TheArch = Arch::AArch64;
                  Out.RegOff = F.RegOff;
                  Out.Id = NextId++;
                  Out.SSAVer = NextVer++;
                }
              }
              Out.Size = F.Size;
              MedOp Ex;
              Ex.Opcode = NdOp::SUBBYTES;
              Ex.Addr = Op.Addr;
              Ex.Output = Out;
              Ex.addInput(Tv);
              Ex.addInput(MedVar::makeConst(Cum, TRI.PointerSize));
              Extracts.push_back(Ex);

              // Define every width-view clobbered by this call from the same
              // proven return field, so existing exact SSA uses stay linked.
              for (const MedCallClobber &Clobber : MF.CallClobbers) {
                if (Clobber.CallSiteId != Op.CallSiteId ||
                    Clobber.Value.RegOff != F.RegOff || Clobber.Value == Out)
                  continue;
                MedOp Alias;
                Alias.Addr = CallAddr;
                Alias.Output = Clobber.Value;
                if (Alias.Output.Size < Out.Size) {
                  Alias.Opcode = NdOp::SUBBYTES;
                  Alias.addInput(Out);
                  Alias.addInput(MedVar::makeConst(0, TRI.PointerSize));
                } else if (Alias.Output.Size > Out.Size) {
                  Alias.Opcode = NdOp::INT_ZEXT;
                  Alias.addInput(Out);
                } else {
                  Alias.Opcode = NdOp::COPY;
                  Alias.addInput(Out);
                }
                Extracts.push_back(Alias);
              }
              Cum += F.Size;
            }
            MF.CallClobbers.erase(
                std::remove_if(MF.CallClobbers.begin(), MF.CallClobbers.end(),
                               [&](const MedCallClobber &Clobber) {
                                 if (Clobber.CallSiteId != Op.CallSiteId)
                                   return false;
                                 return std::any_of(
                                     Fields.begin(), Fields.end(),
                                     [&](const MedReturnReg &F) {
                                       return F.RegOff == Clobber.Value.RegOff;
                                     });
                               }),
                MF.CallClobbers.end());
            Blk.Ops.insert(Blk.Ops.begin() + OI + 1, Extracts.begin(),
                           Extracts.end());
            OI += Extracts.size();
            MaterializedSites.insert(SiteId);
          }
        }
        MF.StructReturnCandidates.erase(
            std::remove_if(MF.StructReturnCandidates.begin(),
                           MF.StructReturnCandidates.end(),
                           [&](const MedStructReturnCandidate &Candidate) {
                             return MaterializedSites.count(
                                        Candidate.CallSiteId) != 0;
                           }),
            MF.StructReturnCandidates.end());
      }
  }
}

namespace {

/// Whether \p Fields is the integer register pair a double-word integer
/// returns in (RDX:RAX, X1:X0), each field a whole register.
bool isIntegerRegisterPair(const std::vector<MedReturnReg> &Fields,
                           const TargetRegInfo &TRI) {
  auto wholeRegister = [&](const MedReturnReg &Field, uint64_t RegOff) {
    return !Field.IsFP && Field.RegOff == RegOff &&
           (Field.Size == 0 || Field.Size == TRI.PointerSize);
  };
  const uint64_t Second = secondIntegerResultRegister(TRI);
  return Second && Fields.size() == 2 &&
         wholeRegister(Fields[0], TRI.IntReturnReg) &&
         wholeRegister(Fields[1], Second);
}

/// Whether \p Stub is the stub of the import its call \p Call reaches, an
/// import whose C declaration does not deny it a record.  The stub's shape
/// is the one its callers read after calling it, the reads that declare the
/// import in C, and the call is the import's own: what it returns is what
/// the callers read.
bool forwardsOwnImport(const BinaryImage &Img, const MedFunc &Stub,
                       const MedOp &Call) {
  const Import *Own = Img.findImportStubAt(Stub.Entry);
  return Own && Call.NumInputs && Call.Inputs[0].isConst() &&
         Img.findImportAt(Call.Inputs[0].ConstVal) == Own &&
         !importDeclaresNoRecord(Img, Call.Inputs[0].ConstVal);
}

} // namespace

// Struct-return tail-call forwarder: `struct S f(args){return g(args);}`
// lowers at -O2 to a lone `b g`, rewritten (CFGBuilder::rewriteAsTailCall) to
// `CALL ret; RETURN ret` carrying only the single integer return register.
// When f returns a small struct across multiple registers -- proven by f's
// own callers, so MF.MultiReturn is already set by the caller-side
// StructRetCallees pass above -- the forwarding call captures only the first
// field register and the RETURN reassembles the trailing fields from
// registers nothing ever wrote (they come back 0: `structfwd` returns {a, 0}
// instead of {a, 2a}).  Two repairs, mirroring how an ordinary struct-return
// call site is modeled (modelCallStructReturn): (1) re-type the in-module
// callee g to the same multi-register struct -- a `return g(...)` returns
// exactly what g returns -- so g actually produces every field register; (2)
// turn the forwarding CALL into a flat aggregate temp with one SUBBYTES per
// field so the RETURN's struct path reads each field register (the emitter
// flattens g's struct result into that temp, the inverse of the callee-side
// aggregate assembly).  Run after the main recoverCallAbi loop so the
// forwarder's IsTailReturn argument recovery (which keys off the CALL still
// writing the integer return register) already ran.  64-bit register struct
// returns only (modelCallStructReturn and the caller-side remodel are gated
// to PointerSize==8; 32-bit aggregates return through sret / the wide-int
// pair).
//
// An import's stub forwards the same way, through the import's slot: to
// this image's own routine, when the loader starts the slot there
// (importOwnRoutine), which is then g; otherwise to another module's
// routine, which keeps the ABI its declaration gives it, so a compiler
// runtime routine declared to return a double word (`__udivti3`,
// CompilerRuntimeDoubleWord.def) forwards the integer register pair, and so
// does the stub of one whose declaration denies it no record when its own
// callers read the pair (GNAT's `ada__command_line__argument` returns a
// String's two pointers): those reads declare the import in C.  A
// forwarder hands its shape to the function it forwards to, which may come
// earlier in the list and forward in turn (`__fixxfti` tail-calls the stub of
// `__fixunsxfti`), so the remodel repeats until no call changes; a remodeled
// call writes a temp and is not remodeled again.
void unifyRegisterRecordCalls(const BinaryImage &Img, PipelineResult &Result) {
  // Go code returns a list of values in registers of its own, which its
  // own passes type (materializeGoCallResults).
  if (Img.Arch != Arch::X64 || Img.ExceptionMetadata.GoModule)
    return;
  const auto &TRI = getTargetRegInfo(Img.Arch);
  llvm::DenseMap<va_t, MedFunc *> Records;
  for (MedFunc &MF : Result.MedFuncs)
    if (MF.MultiReturn.size() >= 2 && !MF.SourceParametersBound &&
        llvm::none_of(MF.MultiReturn,
                      [](const MedReturnReg &F) { return F.IsFP; }))
      Records.try_emplace(MF.Entry, &MF);
  if (Records.empty())
    return;
  // The call of \p Op whose fields its own caller's reads sized, and the
  // function it calls.
  const auto Callee = [&](const MedOp &Op) -> MedFunc * {
    if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
        !Op.Inputs[0].isConst() || Op.Output.Kind != MedVar::Temp ||
        !Op.RegisterReturnFields || Op.SourceCallHint)
      return nullptr;
    MedFunc *Function = Records.lookup(Op.Inputs[0].ConstVal);
    if (!Function ||
        Function->MultiReturn.size() != Op.RegisterReturnFields->size())
      return nullptr;
    const auto &Views = *Op.RegisterReturnFields;
    for (size_t K = 0; K < Views.size(); ++K)
      if (Views[K].IsFP || Views[K].RegOff != Function->MultiReturn[K].RegOff)
        return nullptr;
    return Function;
  };
  for (const MedFunc &MF : Result.MedFuncs)
    for (const MedBlock &Blk : MF.Blocks)
      for (const MedOp &Op : Blk.Ops)
        if (MedFunc *Function = Callee(Op))
          for (size_t K = 0; K < Function->MultiReturn.size(); ++K)
            Function->MultiReturn[K].Size =
                std::max(Function->MultiReturn[K].Size,
                         (*Op.RegisterReturnFields)[K].Size);
  for (MedFunc &MF : Result.MedFuncs) {
    // The calls to widen, by the identity each keeps while temporaries move
    // the operations around it.
    std::vector<std::pair<uint32_t, const MedFunc *>> Calls;
    for (const MedBlock &Blk : MF.Blocks)
      for (const MedOp &Op : Blk.Ops)
        if (const MedFunc *Function = Callee(Op))
          Calls.emplace_back(Op.CallSiteId, Function);
    std::optional<std::pair<int, int>> Fresh;
    for (const auto &[Site, Function] : Calls)
      for (size_t B = 0, Found = 0; B < MF.Blocks.size() && !Found; ++B)
        for (size_t I = 0; I < MF.Blocks[B].Ops.size(); ++I)
          if (MF.Blocks[B].Ops[I].CallSiteId == Site &&
              Callee(MF.Blocks[B].Ops[I]) == Function) {
            widenRecordCarrier(MF, B, I, TRI, Function->MultiReturn, Fresh);
            Found = 1;
            break;
          }
  }
}

void remodelStructReturnForwarderCalls(const BinaryImage &Img,
                                       PipelineResult &Result) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  if (TRI.PointerSize == 8) {
    std::map<va_t, MedFunc *> ByEntryMut;
    for (auto &MF : Result.MedFuncs)
      ByEntryMut[MF.Entry] = &MF;
    bool Changed;
    do {
      Changed = false;
      for (auto &MF : Result.MedFuncs) {
        // The function returns a multi-register struct (proven by its
        // callers).  The forwarder is detected structurally below by the
        // tail `CALL ret; RETURN ret` pattern (rewriteAsTailCall's output)
        // -- not by an empty parameter list, since recoverCallAbi has
        // already surfaced the forwarded incoming arguments as this
        // function's parameters.
        if (MF.MultiReturn.size() < 2)
          continue;
        bool Rewrote = false;
        for (size_t RB = 0; RB < MF.Blocks.size(); ++RB) {
          for (size_t RI = 0; RI < MF.Blocks[RB].Ops.size(); ++RI) {
            const auto Forwarded =
                forwardingCallBefore(MF, RB, RI, MF.MultiReturn);
            if (!Forwarded)
              continue;
            auto &Blk = MF.Blocks[Forwarded->first];
            const size_t I = Forwarded->second;
            auto &Op = Blk.Ops[I];
            if (!Op.NumInputs || !Op.Inputs[0].isConst())
              continue;
            bool ThroughImport = false;
            MedFunc *G =
                forwardingCallee(Img, Result, ByEntryMut, Op, &ThroughImport);
            if (G) {
              // A routine reached through an import's entry took the shape
              // its body confirms before the return contracts settled
              // (propagateStructReturnForwarderShapes), or none.
              if (G->MultiReturn.empty() && !ThroughImport)
                G->MultiReturn = MF.MultiReturn; // g returns what f returns
              // The forwarder's proven shape and the callee's emitted shape
              // must agree (same register in each field) so the SUBBYTES
              // outputs line up with both the call's packed result and the
              // RETURN reassembly.
              if (G->MultiReturn.size() != MF.MultiReturn.size())
                continue;
              bool Match = true;
              for (size_t K = 0; K < MF.MultiReturn.size() && Match; ++K)
                if (G->MultiReturn[K].RegOff != MF.MultiReturn[K].RegOff)
                  Match = false;
              if (!Match)
                continue;
            } else if (!isIntegerRegisterPair(MF.MultiReturn, TRI) ||
                       (!importReturnsDoubleWord(Img, Op.Inputs[0].ConstVal,
                                                 TRI.PointerSize) &&
                        !forwardsOwnImport(Img, MF, Op))) {
              // Another module's routine: a declared double word, or the
              // pair its own stub's callers read.
              continue;
            }
            auto [NextId, NextVer] = freshIdentities(MF);
            MedVar First;
            std::vector<MedOp> Extracts = registerRecordExtracts(
                MF, Op, MF.MultiReturn, TRI, NextId, NextVer, First);
            // rewriteAsTailCall hard-codes the integer return register
            // (X0/RAX) even for HFA forwarders whose fields live in v0/d0.. —
            // wire the RETURN to the first extracted field so SSA stays valid
            // (the struct return path reassembles every field by register
            // regardless).
            MF.Blocks[RB].Ops[RI].Inputs[0] = First;
            Blk.Ops.insert(Blk.Ops.begin() + I + 1, Extracts.begin(),
                           Extracts.end());
            Rewrote = true;
            break;
          }
          if (Rewrote)
            break;
        }
        Changed |= Rewrote;
      }
    } while (Changed);
  }
}

} // namespace neverd
