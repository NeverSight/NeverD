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
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedRegisterRecord.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <bit>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {

namespace {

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
// read it, as widenPairCarrier leaves them. A floating field may also be
// narrower than the call has it, as the float of `{long, float}` in an
// eightbyte whose other half nothing reads (recoverMixedRecordsFromCallers):
// what the call takes beyond it is zero. A carrier read any other way is
// left as it is. \p Fresh holds identities \p F does not name yet.
void resizeRecordCarrier(MedFunc &F, size_t BlockIndex, size_t OpIndex,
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
  bool Resized = false;
  for (size_t K = 0; K < Record.size(); ++K) {
    if (Views[K].IsFP != Record[K].IsFP ||
        Views[K].RegOff != Record[K].RegOff ||
        (Views[K].Size > Record[K].Size && !Record[K].IsFP))
      return;
    Was[K] = Before;
    Is[K] = After;
    Before += Views[K].Size;
    After += Record[K].Size;
    Resized |= Views[K].Size != Record[K].Size;
  }
  if (!Resized)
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
    Fresh = freshMedIdentities(F);
  const bool OneInteger = isWholeIntegerReturnPair(Record, TRI);
  // From the last read back, so that a temporary put before one moves none
  // still to come.
  for (const Read &Each : llvm::reverse(Reads)) {
    std::vector<MedOp> &Ops = F.Blocks[Each.Block].Ops;
    MedOp &Reader = Ops[Each.Op];
    const uint16_t Bytes = Record[Each.Field].Size;
    if (OneInteger || (Each.At == 0 && Reader.Output.Size == Bytes)) {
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
    Whole.Size = Bytes;
    MedOp Extract;
    Extract.Opcode = NdOp::SUBBYTES;
    Extract.Addr = Reader.Addr;
    Extract.Output = Whole;
    Extract.addInput(Carrier);
    Extract.addInput(MedVar::makeConst(Is[Each.Field], TRI.PointerSize));
    std::vector<MedOp> Added{std::move(Extract)};
    if (Each.At + Reader.Output.Size > Bytes) {
      MedVar Extended = Whole;
      Extended.Id = Fresh->first++;
      Extended.Size = Views[Each.Field].Size;
      MedOp Extend;
      Extend.Opcode = NdOp::INT_ZEXT;
      Extend.Addr = Reader.Addr;
      Extend.Output = Extended;
      Extend.addInput(Whole);
      Added.push_back(std::move(Extend));
    }
    Reader.Inputs[0] = Added.back().Output;
    Reader.Inputs[1] = MedVar::makeConst(Each.At, TRI.PointerSize);
    Ops.insert(Ops.begin() + Each.Op, Added.begin(), Added.end());
  }
}

using JoinedPredicates = llvm::SmallDenseSet<MedValueKey, 4, MedValueKeyInfo>;

// A Rust result can change its payload exactly when the tag changes. Follow
// the fields of a proven call, or one arm that computes both at a join.
bool refinesTaggedValues(const MedBlock &Arm, const MedBlock &Exit,
                         const MedVar &Data, const MedOp *Call,
                         const TargetRegInfo &TRI,
                         const JoinedPredicates &Predicates = {}) {
  // Four truth-table rows: (incoming tag, payload test) = 00, 01, 10,
  // 11. A low bit can feed a bitwise operation but only a complete Boolean
  // can be compared with zero or used as a select condition.
  constexpr unsigned Tag = 0b1100, Test = 0b1010, All = 0b1111;
  struct Fact {
    enum { Unknown, Data, Masked, Bit, Replaced } Kind = Unknown;
    unsigned Rows = 0;
    bool Boolean = false;
  };
  MedValueMap<Fact> Values;
  if (Call)
    Values[medValueKey(Call->Output)] = {Fact::Bit, Tag};
  Values[medValueKey(Data)] = {Fact::Data};
  const auto Get = [&](const MedVar &V) -> Fact {
    if (!V.isConst())
      return Values.lookup(medValueKey(V));
    if (isAddressProvenance(V.Provenance))
      return {};
    return {Fact::Bit, V.ConstVal & 1 ? All : 0, V.ConstVal <= 1};
  };
  std::optional<MedVar> Tested;
  const auto Evaluate = [&](const MedOp &Op) -> Fact {
    const auto &In = Op.Inputs;
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (In[I].isConst() && isAddressProvenance(In[I].Provenance))
        return {};
    const Fact A = Get(In[0]);
    if (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
        (Op.Opcode == NdOp::SUBBYTES && In[1].isConst() && !In[1].ConstVal)) {
      // A low slice can test the payload but cannot preserve it.
      if (A.Kind == Fact::Data && Op.Output.Size < Data.Size)
        return {Fact::Masked};
      return A;
    }
    if (Op.Opcode == NdOp::INT_NOT && A.Kind == Fact::Bit)
      return {Fact::Bit, A.Rows ^ All};
    if (Op.Opcode == NdOp::BOOL_NOT && A.Boolean)
      return {Fact::Bit, A.Rows ^ All, true};
    if (Op.NumInputs < 2)
      return {};
    const Fact B = Get(In[1]);
    if (Op.Opcode == NdOp::INT_AND && A.Kind == Fact::Data && In[1].isConst() &&
        In[1].ConstVal)
      return {Fact::Masked};
    if ((Op.Opcode == NdOp::INT_EQUAL || Op.Opcode == NdOp::INT_NOTEQUAL) &&
        In[1].isConst() && !In[1].ConstVal) {
      const bool Equal = Op.Opcode == NdOp::INT_EQUAL;
      if (A.Kind == Fact::Data || A.Kind == Fact::Masked) {
        if (Tested && *Tested != In[0])
          return {};
        Tested = In[0];
        return {Fact::Bit, Equal ? Test : (Test ^ All), true};
      }
      if (A.Boolean)
        return {Fact::Bit, Equal ? (A.Rows ^ All) : A.Rows, true};
    }
    if (Op.Opcode == NdOp::SELECT && A.Boolean) {
      const Fact C = Get(In[2]);
      if (Op.Output.Size >= Data.Size) {
        if (B.Kind == Fact::Data && In[2].isConst())
          return {Fact::Replaced, A.Rows ^ All};
        if (C.Kind == Fact::Data && In[1].isConst())
          return {Fact::Replaced, A.Rows};
      }
      if (B.Boolean && C.Boolean)
        return {Fact::Bit, (A.Rows & B.Rows) | (~A.Rows & C.Rows), true};
    }
    if (A.Kind == Fact::Bit && B.Kind == Fact::Bit) {
      if (Op.Opcode == NdOp::INT_AND)
        return {Fact::Bit, A.Rows & B.Rows, A.Boolean || B.Boolean};
      if (Op.Opcode == NdOp::INT_OR)
        return {Fact::Bit, A.Rows | B.Rows, A.Boolean && B.Boolean};
    }
    return {};
  };
  Fact Status, Payload;
  const auto Trace = [&](llvm::ArrayRef<MedOp> Ops) {
    for (const auto &Op : Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        return false;
      // A store or other consumer can explain an otherwise dead select.
      // Permit a transfer to the result register and W-to-X normalization.
      const bool Transfer =
          (Op.Opcode == NdOp::INT_ZEXT || Op.Opcode == NdOp::COPY) &&
          Op.Output.Kind == MedVar::Reg && Op.Output.Size >= Data.Size &&
          (Op.Output.RegOff == TRI.IntReturnRegs[1] ||
           (Op.Inputs[0].Kind == MedVar::Reg &&
            Op.Output.RegOff == Op.Inputs[0].RegOff));
      if (!Transfer)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (Get(Op.Inputs[I]).Kind == Fact::Replaced)
            return false;
      if (!Op.Output.Size)
        continue;
      const Fact Value = Op.NumInputs ? Evaluate(Op) : Fact{};
      if (Value.Kind != Fact::Unknown)
        Values[medValueKey(Op.Output)] = Value;
      if (Op.Output.Kind != MedVar::Reg)
        continue;
      if (Op.Output.RegOff == TRI.IntReturnRegs[0])
        Status = Op.Output.Size == TRI.PointerSize ? Value : Fact{};
      if (Op.Output.RegOff == TRI.IntReturnRegs[1])
        Payload = Op.Output.Size == TRI.PointerSize ? Value : Fact{};
    }
    return true;
  };
  if (Call) {
    const auto Suffix =
        llvm::ArrayRef(Arm.Ops).drop_front(Call - Arm.Ops.data() + 1);
    return Trace(Suffix) && Status.Boolean && Payload.Kind == Fact::Replaced &&
           std::has_single_bit(Payload.Rows) &&
           (Status.Rows ^ Tag) == Payload.Rows;
  }

  if (!Trace(Arm.Ops))
    return false;
  Status = Payload = {};
  const auto *Whole = aggregateReturnPhi(Exit, TRI.IntReturnRegs[1]);
  for (const auto &Phi : Exit.Phis) {
    Fact Value;
    bool OtherTag = false, OtherBoolean = true;
    for (const auto &[Pred, Input] : Phi.Args)
      if (Pred == Arm.Id)
        Value = Get(Input);
      else if (Input.isConst()) {
        const bool Boolean = Get(Input).Boolean;
        OtherTag |= Boolean && Input.ConstVal == 1;
        OtherBoolean &= Boolean;
      } else
        OtherBoolean &= Predicates.contains(medValueKey(Input));
    // The arm supplies the untagged rows. An alternative can set the
    // tag in that same PHI, or in a separate PHI ORed into the result.
    if (Value.Boolean && OtherTag)
      Value.Rows |= Tag;
    Value.Boolean &= OtherBoolean;
    Values[medValueKey(Phi.Output)] = Value;
    if (&Phi == Whole)
      Payload = Value;
  }
  return Trace(Exit.Ops) && Status.Boolean && Payload.Kind == Fact::Replaced &&
         (Payload.Rows == Test || Payload.Rows == (Test ^ All)) &&
         Status.Rows == (Tag | Payload.Rows);
}

bool refinesTaggedPair(const MedFunc &F, const MedOp &Call,
                       const MedStructReturnCandidate &Candidate,
                       const TargetRegInfo &TRI) {
  if (F.Blocks.size() != 1 || F.SkippedSSA || F.SourceParametersBound ||
      F.SourceTypeHint || F.DoesNotReturn || Call.SourceCallHint ||
      Call.ScalarCallSignature || Call.IntegerCallSignature ||
      Call.Output.Kind != MedVar::Reg ||
      Call.Output.RegOff != TRI.IntReturnReg || Candidate.Fields.size() != 2 ||
      Candidate.Fields[0].RegOff != TRI.IntReturnRegs[0] ||
      Candidate.Fields[1].RegOff != TRI.IntReturnRegs[1] ||
      !isRustMangledName(F.Name))
    return false;
  const auto &Block = F.Blocks.front();
  return Block.Ops.back().Opcode == NdOp::RETURN &&
         refinesTaggedValues(Block, Block, Candidate.Fields[1], &Call, TRI);
}

// A zero input can itself be the payload on the empty-input edge. Do not
// count a merely preserved X1 as another result on an arbitrary edge.
const MedVar *zeroOnEntryEdge(const MedFunc &F, const MedBlock &Exit,
                              const TargetRegInfo &TRI) {
  const auto &Entry = F.Blocks.front();
  const uint64_t Second = TRI.IntReturnRegs[1];
  const PhiNode *Result = aggregateReturnPhi(Exit, Second);
  if (!Result || Entry.Ops.size() < 2)
    return nullptr;
  const auto &Branch = Entry.Ops.back();
  const auto &Compare = Entry.Ops[Entry.Ops.size() - 2];
  if (Branch.Opcode != NdOp::COND_BR || !Branch.Inputs[0].isConst() ||
      Compare.Opcode != NdOp::INT_EQUAL || Compare.Output != Branch.Inputs[1] ||
      !Compare.Inputs[1].isConst() || Compare.Inputs[1].ConstVal != 0 ||
      isAddressProvenance(Compare.Inputs[1].Provenance))
    return nullptr;
  const auto &Input = Compare.Inputs[0];
  if (Input.Kind != MedVar::Reg || Input.RegOff != Second ||
      Input.Size != TRI.PointerSize)
    return nullptr;
  for (const auto &B : F.Blocks) {
    if (B.StartAddr != Branch.Inputs[0].ConstVal)
      continue;
    const auto *Join = aggregateReturnPhi(B, Second);
    for (const auto &[Pred, Value] : Result->Args)
      if (Pred == B.Id) {
        if (!Join)
          return Value == Input && B.ExceptionalPreds.empty() &&
                         B.Preds.size() == 1 && B.Preds[0] == Entry.Id
                     ? &Value
                     : nullptr;
        if (Value != Join->Output)
          return nullptr;
        for (const auto &[From, Arg] : Join->Args)
          if (From == Entry.Id && Arg == Input)
            return &Arg;
      }
  }
  return nullptr;
}

} // namespace

bool recoverJoinedTaggedPair(MedFunc &F, const TargetRegInfo &TRI,
                             BinaryFormat Format) {
  if (F.SkippedSSA || !F.CompleteLiftCoverage ||
      !F.UnsafeIndirectBranchAddresses.empty() || F.SourceParametersBound ||
      F.SourceTypeHint || F.DoesNotReturn)
    return false;
  const MedBlock *Exit = nullptr;
  for (const auto &B : F.Blocks)
    if (!B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN) {
      if (Exit || B.Preds.size() < 2 || !B.ExceptionalPreds.empty())
        return false;
      Exit = &B;
    }
  if (!Exit)
    return false;
  // Look for a single arm selecting the payload and its tag under one
  // condition. Validate the two reaching definitions at the shared return.
  const MedBlock *Arm = nullptr;
  const MedVar *Data = nullptr;
  JoinedPredicates Predicates;
  for (const auto &B : F.Blocks) {
    if (B.Succs.size() != 1 || B.Succs.front() != Exit->Id)
      continue;
    bool HasTag = false, Ambiguous = false;
    const MedOp *Payload = nullptr;
    for (const auto &Op : B.Ops)
      if (Op.Opcode == NdOp::SELECT) {
        const bool L = Op.Inputs[1].isConst(), R = Op.Inputs[2].isConst();
        if (L && R && Op.Inputs[1].ConstVal <= 1 &&
            Op.Inputs[2].ConstVal <= 1 &&
            !isAddressProvenance(Op.Inputs[1].Provenance) &&
            !isAddressProvenance(Op.Inputs[2].Provenance)) {
          Predicates.insert(medValueKey(Op.Output));
          Ambiguous |= HasTag;
          HasTag = true;
        } else if (L != R) {
          Ambiguous |= Payload != nullptr;
          Payload = &Op;
        }
      }
    if (!HasTag || !Payload || Ambiguous)
      continue;
    if (Arm)
      return false;
    Arm = &B;
    Data = &Payload->Inputs[Payload->Inputs[1].isConst() ? 2 : 1];
  }
  if (!Arm ||
      !refinesTaggedValues(*Arm, *Exit, *Data, nullptr, TRI, Predicates))
    return false;
  const MedReturnReg Pair[] = {{TRI.IntReturnRegs[0], TRI.PointerSize, false},
                               {TRI.IntReturnRegs[1], TRI.PointerSize, false}};
  if (!returnsStructFields(F, Pair, TRI.TheArch, Format,
                           /*PreservedArguments=*/false, nullptr,
                           zeroOnEntryEdge(F, *Exit, TRI)))
    return false;
  F.MultiReturn.assign(std::begin(Pair), std::end(Pair));
  return true;
}

/// Every direct call of a function of this module whose register record is
/// proven (MedFunc::MultiReturn) returns that record, wherever its caller
/// reads the results.  modelCallStructReturn remodels only a call whose own
/// block reads them, not one whose results reach a PHI or a later block
/// (`x = c ? g(a) : h(b);`), which then read what the call clobbered.  A
/// call already remodeled writes a temp; one whose result register is no
/// field of the record is left alone, since no field defines its reads.  A
/// record with a vector eightbyte also takes the call that wrote its register
/// whole, as a caller that reads only the double of `{long, double}` has it:
/// that call returned a scalar float where the callee returns the record.  A
/// call remodeled already takes such a record's own widths, which its readers
/// see from here on.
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
    for (size_t B = 0; B < MF.Blocks.size(); ++B) {
      MedBlock &Blk = MF.Blocks[B];
      for (size_t I = 0; I < Blk.Ops.size(); ++I) {
        MedOp &Op = Blk.Ops[I];
        if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
            !Op.Inputs[0].isConst() || !Op.Output.Size)
          continue;
        const va_t Target = Op.Inputs[0].ConstVal;
        const auto It = Records.find(Target);
        if (It == Records.end())
          continue;
        // Every caller of the function takes its record from here on, the
        // reads a call's own block did not show (registerRecordViews) too.
        const auto BindViews = [&] {
          if (!Fresh)
            Fresh = freshMedIdentities(MF);
          const std::vector<MedOp> Views =
              registerRecordViews(MF, Blk.Ops[I], TRI, Fresh->first);
          Blk.Ops.insert(Blk.Ops.begin() + I + 1, Views.begin(), Views.end());
        };
        const bool Vector = hasVectorEightbyte(*It->second, TRI);
        if (Op.Output.Kind == MedVar::Temp && Op.RegisterReturnFields &&
            Vector) {
          resizeRecordCarrier(MF, B, I, TRI, *It->second, Fresh);
          BindViews();
          continue;
        }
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
                     (Vector || (F.Size ? F.Size : 8) == Op.Output.Size);
            }))
          continue;
        if (!Fresh)
          Fresh = freshMedIdentities(MF);
        MedVar First;
        const std::vector<MedOp> Extracts = registerRecordExtracts(
            MF, Op, *It->second, TRI, Fresh->first, Fresh->second, First);
        Blk.Ops.insert(Blk.Ops.begin() + I + 1, Extracts.begin(),
                       Extracts.end());
        if (Vector)
          BindViews();
        I += Extracts.size();
      }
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
void materializeKnownStructReturnCallSites(
    const BinaryImage &Img, PipelineResult &Result,
    std::vector<DeferredPairTail> *Tails) {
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
    const auto NominatePair = [&](const MedOp &Giver, bool FirstWordRead) {
      const va_t Target = Giver.Inputs[0].ConstVal;
      if (Giver.SourceCallHint || ByEntry.count(Target) ||
          Img.findImportAt(Target) ||
          Result.CallPrototypeArguments.count(Target) ||
          Result.CallUserPrototypes.count(Target))
        return;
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
      if (FirstWordRead)
        OmittedFirstWordObserved.insert(Target);
    };
    for (const MedFunc &Caller : Result.MedFuncs) {
      for (const InPlaceRecordCall &Taken : inPlaceRecordCalls(
               Caller, Result.CallEntryReadGPRs.get(), TRI, Img.abiFormat()))
        NominatePair(*Taken.Call, Taken.FirstWordRead);
      // A wrapper's callers may prove both words even when only the
      // wrapper is selected. Its tail destination must still prove them.
      if (!isWholeIntegerReturnPair(Caller.MultiReturn, TRI))
        continue;
      for (const auto &Blk : Caller.Blocks) {
        if (Blk.Ops.size() < 2 || !Blk.Ops.back().IsTailCall)
          continue;
        const auto &Call = Blk.Ops[Blk.Ops.size() - 2];
        if (Call.Opcode == NdOp::CALL && Call.IsTailCall && Call.NumInputs &&
            Call.Inputs[0].isConst() &&
            forwardsRegisterResults(Call, Blk.Ops.back()))
          NominatePair(Call, true);
      }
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
        if (Candidate.HasUnobservedFields)
          continue;
        const Import *Imp = Img.findImportAt(Call->Inputs[0].ConstVal);
        if (!Imp) {
          if (!Caller.MultiReturn.empty())
            continue;
          const auto It = MRByEntry.find(Call->Inputs[0].ConstVal);
          if (It != MRByEntry.end() &&
              isWholeIntegerReturnPair(It->second, TRI) &&
              !Result.CallPrototypeArguments.count(Caller.Entry) &&
              !Result.CallUserPrototypes.count(Caller.Entry) &&
              refinesTaggedPair(Caller, *Call, Candidate, TRI)) {
            Caller.MultiReturn = It->second;
            MRByEntry.emplace(Caller.Entry, It->second);
          }
          continue;
        }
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
            auto It = MRByEntry.find(Op.Inputs[0].ConstVal);
            if (It == MRByEntry.end())
              continue;
            if (OI + 1 < Blk.Ops.size() &&
                Blk.Ops[OI + 1].Opcode == NdOp::RETURN) {
              if (Tails && isWholeIntegerReturnPair(It->second, TRI) &&
                  (ByEntry.count(It->first) || OmittedShapes.count(It->first)))
                Tails->push_back({&MF, size_t(&Blk - MF.Blocks.data()),
                                  Op.CallSiteId, It->first});
              continue;
            }
            // A non-register result already remodeled as a wide value
            // must not be replaced. The callee can also have no default
            // integer output; in that case require this call's own complete
            // floating aggregate candidate, not just agreement at another site.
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
    if (MF.MultiReturn.size() >= 2 && !MF.SourceParametersBound)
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
      if (Views[K].IsFP != Function->MultiReturn[K].IsFP ||
          Views[K].RegOff != Function->MultiReturn[K].RegOff)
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
            resizeRecordCarrier(MF, B, I, TRI, Function->MultiReturn, Fresh);
            Found = 1;
            break;
          }
  }
}

void remodelStructReturnForwarderCalls(const BinaryImage &Img,
                                       PipelineResult &Result,
                                       llvm::ArrayRef<DeferredPairTail> Tails) {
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
                forwardingCallBefore(MF, RB, RI, MF.MultiReturn, TRI);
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
            auto [NextId, NextVer] = freshMedIdentities(MF);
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
  if (Tails.empty())
    return;
  // Capture a proven X0:X1 pair even if the wrapper only returns X0 or
  // the callee was omitted. This does not widen the wrapper's signature.
  const std::vector<MedReturnReg> Pair{
      {TRI.IntReturnReg, TRI.PointerSize, false},
      {secondIntegerResultRegister(TRI), TRI.PointerSize, false}};
  MedFunc *Last = nullptr;
  std::pair<int, int> Fresh;
  for (const auto &Tail : Tails) {
    auto &MF = *Tail.Caller;
    auto &Ops = MF.Blocks[Tail.Block].Ops;
    if (Ops.size() < 2 || Ops.back().Opcode != NdOp::RETURN ||
        (!MF.MultiReturn.empty() &&
         !isWholeIntegerReturnPair(MF.MultiReturn, TRI)))
      continue;
    auto &Call = Ops[Ops.size() - 2];
    if (Call.Opcode != NdOp::CALL || Call.CallSiteId != Tail.Site ||
        !Call.NumInputs || !Call.Inputs[0].isConst() ||
        Call.Inputs[0].ConstVal != Tail.Target ||
        Call.Output.Kind != MedVar::Reg ||
        Call.Output.RegOff != TRI.IntReturnReg ||
        Call.Output.Size != TRI.PointerSize || Call.SourceCallHint ||
        Call.ScalarCallSignature || Call.IntegerCallSignature ||
        !forwardsRegisterResults(Call, Ops.back()))
      continue;
    if (Last != &MF) {
      Fresh = freshMedIdentities(MF);
      Last = &MF;
    }
    MedVar First;
    const auto Extracts = registerRecordExtracts(
        MF, Call, Pair, TRI, Fresh.first, Fresh.second, First);
    Ops.back().Inputs[0] = First;
    Ops.insert(Ops.end() - 1, Extracts.begin(), Extracts.end());
  }
}

} // namespace neverd
