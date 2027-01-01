//===- PipelineStructReturn.cpp - Aggregate return recovery --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Whole-module recovery of multi-register struct, HFA, and wide-vector
/// returns.
///
//===----------------------------------------------------------------------===//

#include "../ir/AArch64/AAPCS64WordPair.h"
#include "PipelineCallAbiDetail.h"
#include "PipelineReturnModelingDetail.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedRegisterRecord.h"
#include "neverd/ir/med/MedReturnArguments.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {

// A caller's field reads propose a shape. Each finite path to a return must
// pass a complete, defined write, or preserve an observed argument. A loop
// backedge alone supplies no initial value, and calls cut off older writes.
// A caller that reads only the second word observed no argument passed
// through: an untouched register is then what the caller itself left.
namespace {
/// Whether \p Function is an outline atomic helper that returns one register
/// (libc::outlineAtomicResultBytes), which keeps the X1 its callers may hold
/// a value in across the call: a later read of X1 is the caller's own.
bool returnsOneWordAtomically(const MedFunc &Function, Arch Architecture,
                              BinaryFormat Format, unsigned WordBytes) {
  const auto Bytes = libc::outlineAtomicResultBytes(
      cNameOfSymbol(Function.Name, Format, Architecture));
  return Bytes && *Bytes <= WordBytes;
}
} // namespace

bool returnsStructFields(const MedFunc &Function,
                         llvm::ArrayRef<MedReturnReg> Shape, Arch Architecture,
                         BinaryFormat Format, bool PreservedArguments,
                         const std::set<va_t> *RecordCallees) {
  return returnsStructFields(Function, Shape, Architecture, Format,
                             PreservedArguments, RecordCallees, nullptr);
}

bool returnsStructFields(const MedFunc &Function,
                         llvm::ArrayRef<MedReturnReg> Shape, Arch Architecture,
                         BinaryFormat Format, bool PreservedArguments,
                         const std::set<va_t> *RecordCallees,
                         const MedVar *ZeroInput) {
  if (Function.SkippedSSA || Function.Blocks.empty())
    return false;
  const auto &TRI = getTargetRegInfo(Architecture);
  if (Shape.size() >= 2 &&
      returnsOneWordAtomically(Function, Architecture, Format, TRI.PointerSize))
    return false;
  using Key = std::tuple<MedVar::VarKind, int, int>;
  const auto Identity = [](const MedVar &V) -> Key {
    return {V.Kind, V.Id, V.SSAVer};
  };
  std::map<int, const MedBlock *> Blocks;
  // EntryValues: the registers' values on entry, each seeded by a copy of
  // itself.
  std::set<Key> Definitions, Unknown, EntryValues;
  std::map<Key, std::vector<Key>> Users, SameRegister;
  llvm::SmallPtrSet<const MedOp *, 32> LowViews;
  for (const MedBlock &Block : Function.Blocks) {
    Blocks.emplace(Block.Id, &Block);
    for (const PhiNode &Phi : Block.Phis)
      Definitions.insert(Identity(Phi.Output));
    llvm::DenseMap<uint64_t, const MedOp *> LastRegisterWrites;
    for (const MedOp &Op : Block.Ops) {
      if (Op.Output.Size)
        Definitions.insert(Identity(Op.Output));
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Output == Op.Inputs[0])
        EntryValues.insert(Identity(Op.Output));
      for (const MedVar &Output : Op.IntrinsicOutputs)
        Definitions.insert(Identity(Output));
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        LastRegisterWrites.clear();
      const MedVar &Out = Op.Output;
      if (Out.Kind != MedVar::Reg || !Out.Size)
        continue;
      bool View = false;
      if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
          Op.Inputs[1].isConst()) {
        const MedVar &Input = Op.Inputs[0];
        if (Input.Kind == MedVar::Reg)
          View = isSameRegisterLowSlice(Out.RegOff, Out.Size, Input.RegOff,
                                        Input.Size, Op.Inputs[1].ConstVal);
        if (!View)
          if (const auto It = LastRegisterWrites.find(Out.RegOff);
              It != LastRegisterWrites.end()) {
            const MedOp &Whole = *It->second;
            // Copy propagation can replace the wide register operand with
            // the temporary that supplied it. The low slice still observes
            // that same complete write, including across unrelated writes.
            View = Whole.Opcode == NdOp::COPY && Whole.NumInputs == 1 &&
                   Whole.Inputs[0] == Input &&
                   isSameRegisterLowSlice(
                       Out.RegOff, Out.Size, Whole.Output.RegOff,
                       Whole.Output.Size, Op.Inputs[1].ConstVal);
          }
      }
      if (View)
        LowViews.insert(&Op);
      else
        LastRegisterWrites[Out.RegOff] = &Op;
    }
  }
  // A direct call of a routine that returns the record writes the field
  // registers it leaves, as its remodeled call would.
  std::set<uint32_t> RecordCalls;
  if (RecordCallees)
    for (const MedBlock &Block : Function.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
            Op.Inputs[0].isConst() &&
            RecordCallees->count(Op.Inputs[0].ConstVal))
          RecordCalls.insert(Op.CallSiteId);
  const auto FieldRegister = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg &&
           llvm::any_of(Shape, [&](const MedReturnReg &Field) {
             return V.RegOff == Field.RegOff &&
                    V.Size >= (Field.Size ? Field.Size : 8);
           });
  };
  for (const auto &Clobber : Function.CallClobbers)
    if (RecordCalls.count(Clobber.CallSiteId) && FieldRegister(Clobber.Value))
      Definitions.insert(Identity(Clobber.Value));
    else
      Unknown.insert(Identity(Clobber.Value));
  // A join of a computed result and an unchanged argument is not a
  // complete write on every path. Only propagate this fact through
  // identity transfers of the same register, not through arithmetic.
  const auto Forward = [&](const MedVar &Output, const MedVar &Input) {
    if (!PreservedArguments && Output.Kind == MedVar::Reg &&
        Input.Kind == MedVar::Reg && Output.RegOff == Input.RegOff &&
        Output.Size == Input.Size)
      SameRegister[Identity(Input)].push_back(Identity(Output));
  };
  const auto Depend = [&](const MedVar &Output, const MedVar &Input) {
    if (!Output.Size || Input.isConst() || Input.Kind == MedVar::Param)
      return;
    const Key Out = Identity(Output), In = Identity(Input);
    if (Input.Kind == MedVar::Unspecified || !Definitions.count(In))
      Unknown.insert(Out);
    else
      Users[In].push_back(Out);
  };
  for (const MedBlock &Block : Function.Blocks) {
    const llvm::SmallDenseSet<int, 8> Predecessors(Block.Preds.begin(),
                                                   Block.Preds.end());
    for (const PhiNode &Phi : Block.Phis) {
      // A PHI can be the only remaining definition after constant/copy
      // propagation. It supplies a field only when every incoming path
      // supplies all of its bytes; absent inputs are not implicit constants.
      bool Complete = !Phi.Args.empty() && Block.ExceptionalPreds.empty() &&
                      Phi.Args.size() == Predecessors.size();
      llvm::SmallDenseSet<int, 8> Incoming;
      for (const auto &[Pred, Input] : Phi.Args) {
        Complete &= Predecessors.contains(Pred) &&
                    Incoming.insert(Pred).second &&
                    Input.Size >= Phi.Output.Size;
        Depend(Phi.Output, Input);
        if (&Input != ZeroInput)
          Forward(Phi.Output, Input);
      }
      if (!Complete)
        Unknown.insert(Identity(Phi.Output));
      if (Phi.ExceptionalEntry)
        Depend(Phi.Output, *Phi.ExceptionalEntry);
    }
    for (const MedOp &Op : Block.Ops) {
      const bool Seed = Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                        Op.Output == Op.Inputs[0];
      if (Seed) {
        const bool Parameter =
            Op.Output.Kind == MedVar::Reg &&
            ((Op.Output.RegOff == TRI.StackPointer &&
              Op.Output.Size == TRI.PointerSize) ||
             llvm::any_of(Function.Params, [&](const auto &P) {
               return P.RegOff == Op.Output.RegOff && P.Size >= Op.Output.Size;
             }));
        if (!Parameter)
          Unknown.insert(Identity(Op.Output));
        continue;
      }
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
        Forward(Op.Output, Op.Inputs[0]);
      for (unsigned I = 0; I != Op.NumInputs; ++I) {
        Depend(Op.Output, Op.Inputs[I]);
        for (const MedVar &Output : Op.IntrinsicOutputs)
          Depend(Output, Op.Inputs[I]);
      }
    }
  }
  // Propagate missing inputs once through the SSA use graph, including PHIs
  // and arithmetic. A copy cannot turn an implicit call clobber into a field.
  const auto Propagate = [](std::set<Key> &Values, const auto &Edges) {
    std::vector<Key> Pending(Values.begin(), Values.end());
    for (size_t I = 0; I < Pending.size(); ++I)
      if (const auto Found = Edges.find(Pending[I]); Found != Edges.end())
        for (const Key &User : Found->second)
          if (Values.insert(User).second)
            Pending.push_back(User);
  };
  Propagate(Unknown, Users);
  if (!SameRegister.empty())
    Propagate(EntryValues, SameRegister);

  bool SawReturn = false;
  for (const auto &Field : Shape) {
    if (PreservedArguments &&
        returnsArgumentUnchanged(Function, Field, TRI, Format))
      continue;
    // A block end is checked once per field even when many returns share
    // predecessors. The first visit enqueues every path before marking it.
    std::set<int> SeenEnds;
    std::vector<std::pair<const MedBlock *, size_t>> Work;
    for (const MedBlock &Block : Function.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I)
        if (Block.Ops[I].Opcode == NdOp::RETURN) {
          SawReturn = true;
          Work.emplace_back(&Block, I);
        }
    while (!Work.empty()) {
      const auto [Block, Before] = Work.back();
      Work.pop_back();
      if (Before == Block->Ops.size() && !SeenEnds.insert(Block->Id).second)
        continue;
      bool Written = false;
      for (size_t I = Before; I-- > 0;) {
        const MedOp &Op = Block->Ops[I];
        const MedVar &Out = Op.Output;
        if (Out.Kind != MedVar::Reg || !Out.Size ||
            Out.RegOff >= Field.RegOff + Field.Size ||
            Field.RegOff >= Out.RegOff + Out.Size) {
          // A call cuts off older register writes, but its explicit result
          // is a new definition. Check that output with the same definedness
          // rule as a copy of it; do not confuse it with a call clobber. A
          // call that returns the record writes the field itself.
          if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
            if (RecordCalls.count(Op.CallSiteId)) {
              Written = true;
              break;
            }
            return false;
          }
          continue;
        }
        // A synthetic low-byte view doesn't overwrite the full register.
        if (LowViews.contains(&Op))
          continue;
        // A copy of the register's own value on entry passes it back; one
        // of a value it took later, as copy propagation leaves where code
        // kept the register across a call (`mov x21, x1; bl f; mov x1,
        // x21`), writes it.
        const bool SelfCopy = Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                              Op.Inputs[0].Kind == MedVar::Reg &&
                              Op.Inputs[0].RegOff == Out.RegOff &&
                              Op.Inputs[0].Size == Out.Size &&
                              (EntryValues.count(Identity(Op.Inputs[0])) ||
                               !Definitions.count(Identity(Op.Inputs[0])));
        if (SelfCopy)
          continue;
        if (Out.RegOff != Field.RegOff || Out.Size < Field.Size ||
            Unknown.count(Identity(Out)))
          return false;
        Written = true;
        break;
      }
      if (Written)
        continue;
      if (const PhiNode *Whole = aggregateReturnPhi(*Block, Field.RegOff)) {
        if (Whole->Output.Size < Field.Size ||
            Unknown.count(Identity(Whole->Output)) ||
            (!PreservedArguments && EntryValues.count(Identity(Whole->Output))))
          return false;
        continue;
      }
      if (Block->Preds.empty() || !Block->ExceptionalPreds.empty())
        return false;
      for (int Pred : Block->Preds) {
        const auto Found = Blocks.find(Pred);
        if (Found == Blocks.end())
          return false;
        Work.emplace_back(Found->second, Found->second->Ops.size());
      }
    }
  }
  // All fields may be unchanged parameters, with no walk needed above.
  if (!SawReturn)
    for (const MedBlock &Block : Function.Blocks)
      for (const MedOp &Op : Block.Ops)
        SawReturn |= Op.Opcode == NdOp::RETURN;
  return SawReturn;
}

namespace {

/// Under a convention whose calls return one register (Windows x64), a
/// routine of the module returns an integer pair in RAX:RDX where a caller
/// reads RDX as its direct call left it and every return of the routine
/// writes both words (returnsStructFields, with no argument passed back
/// counted): rustc's internal ABI returns a scalar pair so on Windows too.
/// A routine nothing proves is left as the convention has it, its calls
/// returning RAX alone, and so is Go code, whose results Go's internal ABI
/// gives (materializeGoCallResults).  A routine whose returns take RDX from
/// a call of a routine of the module makes that routine a candidate too.  A
/// round after a proof first remodels the calls of the routines that return
/// a pair (materializeKnownStructReturnCallSites), which may prove a routine
/// returning what such a call gives, so the search repeats while it proves
/// one or finds a candidate.
void recoverSingleRegisterPairs(const BinaryImage &Img,
                                PipelineResult &Result) {
  const CallArgumentConvention *Convention =
      callArgumentConvention(Img.Arch, Img.abiFormat());
  const auto &TRI = getTargetRegInfo(Img.Arch);
  if (Img.Arch != Arch::X64 || !Convention ||
      !Convention->SingleRegisterReturns || !TRI.IntReturnReg2 ||
      Img.ExceptionMetadata.GoModule)
    return;
  const std::vector<MedReturnReg> Pair = {
      {TRI.IntReturnReg, TRI.PointerSize, false},
      {TRI.IntReturnReg2, TRI.PointerSize, false}};
  // A declared prototype gives its routine's result: `IoGetRelatedDeviceObject`
  // returns a pointer, also where a caller writes only DL after a call of it
  // and so seems to read the rest of RDX.
  std::map<va_t, MedFunc *> ByEntry;
  for (MedFunc &MF : Result.MedFuncs)
    if (!Result.CallPrototypeArguments.count(MF.Entry))
      ByEntry.emplace(MF.Entry, &MF);
  // The routines a caller reads RDX after a direct call of, as the call
  // left it; remodeling calls adds none.
  std::set<va_t> Read;
  for (const MedFunc &Caller : Result.MedFuncs) {
    // The direct calls of the module's routines that still return one
    // register, by call site.
    std::map<uint32_t, va_t> Targets;
    for (const MedBlock &Block : Caller.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (!Op.Dead && Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
            Op.Inputs[0].isConst() && Op.Output.Kind == MedVar::Reg &&
            !Op.SourceCallHint &&
            (ByEntry.count(Op.Inputs[0].ConstVal) ||
             (hasSingleWin64WordArgument(Op) &&
              !Img.findImportAt(Op.Inputs[0].ConstVal) &&
              !Result.CallPrototypeArguments.count(Op.Inputs[0].ConstVal) &&
              !Result.CallUserPrototypes.count(Op.Inputs[0].ConstVal))))
          Targets.emplace(Op.CallSiteId, Op.Inputs[0].ConstVal);
    if (Targets.empty())
      continue;
    // Only an observed byte is evidence. A low-byte write preserves
    // the upper seven bytes of RDX, even if no operation ever reads them.
    // Do not assume that an unobserved register is itself a result: this
    // is precisely what the caller must prove.
    MedByteDemand Demand(TRI, /*OtherRegistersRead=*/false);
    for (const MedBlock &Block : Caller.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        Demand.define(Phi);
      for (const MedOp &Op : Block.Ops)
        if (!Op.Dead)
          Demand.define(Op);
    }
    Demand.settle();
    for (const MedCallClobber &Clobber : Caller.CallClobbers)
      if (Clobber.Value.Kind == MedVar::Reg &&
          Clobber.Value.RegOff == TRI.IntReturnReg2)
        if (const auto Target = Targets.find(Clobber.CallSiteId);
            Target != Targets.end() && Demand.reads(Clobber.Value))
          Read.insert(Target->second);
  }
  if (Read.empty())
    return;
  // A selected function can call an image routine whose body it does not
  // emit. The bounded reader proves its fields on every return, just as for
  // a retained body. Neither field can be an unchanged incoming argument.
  std::map<va_t, std::vector<MedReturnReg>> Omitted;
  for (auto It = Read.begin(); It != Read.end();) {
    if (ByEntry.count(*It)) {
      ++It;
    } else {
      Omitted.emplace(*It, Pair);
      It = Read.erase(It);
    }
  }
  confirmOmittedStructReturns(Img, Result, Omitted, {});
  if (!Omitted.empty())
    materializeX64RecordCallSites(Img, Result, Omitted);
  if (Read.empty())
    return;
  // The routines whose calls give \p MF's returns their RDX: the calls the
  // walk back from each return meets before any write of RDX.
  const auto ReturnedCallees = [&](const MedFunc &MF) {
    std::set<va_t> Callees;
    std::map<int, const MedBlock *> Blocks;
    for (const MedBlock &Block : MF.Blocks)
      Blocks.emplace(Block.Id, &Block);
    std::vector<std::pair<const MedBlock *, size_t>> Work;
    for (const MedBlock &Block : MF.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I)
        if (Block.Ops[I].Opcode == NdOp::RETURN)
          Work.emplace_back(&Block, I);
    std::set<int> Seen;
    while (!Work.empty()) {
      const auto [Block, Before] = Work.back();
      Work.pop_back();
      bool Ended = false;
      for (size_t I = Before; I-- > 0 && !Ended;) {
        const MedOp &Op = Block->Ops[I];
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          if (Op.Opcode == NdOp::CALL && Op.NumInputs >= 1 &&
              Op.Inputs[0].isConst() && ByEntry.count(Op.Inputs[0].ConstVal))
            Callees.insert(Op.Inputs[0].ConstVal);
          Ended = true;
        } else if (Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
                   Op.Output.RegOff < TRI.IntReturnReg2 + TRI.PointerSize &&
                   TRI.IntReturnReg2 < Op.Output.RegOff + Op.Output.Size) {
          Ended = true;
        }
      }
      if (Ended)
        continue;
      for (const int Pred : Block->Preds)
        if (const auto It = Blocks.find(Pred);
            It != Blocks.end() && Seen.insert(Pred).second)
          Work.emplace_back(It->second, It->second->Ops.size());
    }
    return Callees;
  };
  // Each candidate is tried when it joins and again once a routine whose
  // call gives it RDX is proven, which remodels that call.
  std::set<va_t> Try = Read;
  std::map<va_t, std::set<va_t>> Waiting;
  bool Pending = llvm::any_of(Result.MedFuncs, [](const MedFunc &MF) {
    return MF.MultiReturn.size() >= 2;
  });
  for (int Round = 0;
       Round < limits::pipeline::kSingleRegisterPairRoundLimit && !Try.empty();
       ++Round) {
    if (Pending)
      materializeKnownStructReturnCallSites(Img, Result);
    std::set<va_t> Next;
    Pending = false;
    for (const va_t Entry : Try) {
      MedFunc &MF = *ByEntry.at(Entry);
      if (!MF.MultiReturn.empty() || MF.SourceParametersBound)
        continue;
      if (returnsStructFields(MF, Pair, Img.Arch, Img.abiFormat(),
                              /*PreservedArguments=*/false)) {
        MF.MultiReturn = Pair;
        Pending = true;
        if (const auto It = Waiting.find(Entry); It != Waiting.end())
          Next.insert(It->second.begin(), It->second.end());
        continue;
      }
      for (const va_t Callee : ReturnedCallees(MF)) {
        Waiting[Callee].insert(Entry);
        if (Read.insert(Callee).second)
          Next.insert(Callee);
      }
    }
    Try = std::move(Next);
  }
}

} // namespace

// A small struct returned by value across multiple registers (x86-64 SysV
// eightbytes / AArch64 HFA): the caller-side remodel (modelCallStructReturn,
// run during low->med) rewrote each such direct call to produce a flat
// aggregate temp it SUBBYTES into the field return registers.  Read that
// remodeling back to learn each callee's multi-register return shape, then
// re-type the callee so its RETURN emits the matching LLVM aggregate and the
// backend's ABI lowering places the fields in the right registers.
void recoverStructReturnFromCallers(const BinaryImage &Img,
                                    PipelineResult &Result) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  if (TRI.PointerSize == 8) {
    std::map<va_t, std::vector<MedReturnReg>> StructRetCallees;
    for (const auto &MF : Result.MedFuncs)
      for (const auto &Blk : MF.Blocks)
        for (size_t I = 0; I < Blk.Ops.size(); ++I) {
          const auto &Op = Blk.Ops[I];
          // Source ABI components are projection metadata; they must not
          // become caller-derived evidence for the binary rewrite ABI.
          if (Op.SourceCallHint || Op.Opcode != NdOp::CALL ||
              Op.Output.Kind != MedVar::Temp || Op.NumInputs < 1 ||
              !Op.Inputs[0].isConst())
            continue;
          std::vector<MedReturnReg> Desc;
          const bool Named = Op.RegisterReturnFields &&
                             hasVectorEightbyte(*Op.RegisterReturnFields, TRI);
          if (Named)
            Desc = *Op.RegisterReturnFields;
          for (size_t J = I + 1; !Named && J < Blk.Ops.size(); ++J) {
            const auto &Ex = Blk.Ops[J];
            if (Ex.Opcode != NdOp::SUBBYTES || Ex.NumInputs < 1 ||
                Ex.Inputs[0].Kind != MedVar::Temp ||
                Ex.Inputs[0].Id != Op.Output.Id ||
                Ex.Output.Kind != MedVar::Reg)
              break;
            MedReturnReg RR;
            RR.RegOff = Ex.Output.RegOff;
            RR.Size = Ex.Output.Size;
            RR.IsFP = TRI.isVectorReg(Ex.Output.RegOff);
            Desc.push_back(RR);
          }
          if (Desc.size() < 2)
            continue;
          // A caller reads as much of each register as it uses, so two
          // callers read different widths of one: `test al, 1` and
          // `test eax, eax` after a call that returns a tag and a value.
          // The callee returns in each register what the widest reads of
          // it, whichever caller is met last; each call takes that record
          // (resizeRecordCarrier) and keeps its own views of it. Callers
          // that read other registers leave the last one's, as before.
          const auto [Known, New] =
              StructRetCallees.try_emplace(Op.Inputs[0].ConstVal, Desc);
          if (New)
            continue;
          std::vector<MedReturnReg> &Shape = Known->second;
          const bool SameRegisters =
              Shape.size() == Desc.size() &&
              std::equal(Shape.begin(), Shape.end(), Desc.begin(),
                         [](const MedReturnReg &A, const MedReturnReg &B) {
                           return A.RegOff == B.RegOff && A.IsFP == B.IsFP;
                         });
          // Only where every call then takes the function's record
          // (unifyRegisterRecordCalls): x86-64, outside Go's own results.
          if (!SameRegisters || Img.Arch != Arch::X64 ||
              Img.ExceptionMetadata.GoModule) {
            Shape = std::move(Desc);
            continue;
          }
          for (size_t Field = 0; Field < Shape.size(); ++Field)
            Shape[Field].Size = std::max(Shape[Field].Size, Desc[Field].Size);
        }
    if (!StructRetCallees.empty())
      for (auto &MF : Result.MedFuncs)
        if (auto It = StructRetCallees.find(MF.Entry);
            It != StructRetCallees.end() &&
            !returnsOneWordAtomically(MF, Img.Arch, Img.Format,
                                      TRI.PointerSize))
          MF.MultiReturn = It->second;
    // A compiler runtime routine declared to return a double word returns
    // the integer pair from its definition too (CompilerRuntimeDoubleWord.def):
    // libgcc_s defines the __fixunsdfti its calls reach through its PLT entry.
    // So does the routine's PLT entry, which returns what the routine does,
    // whichever half its callers read: `(n / d) >> 64` reads only RDX after
    // `call __udivti3@plt`.
    if (TRI.IntReturnReg2)
      for (auto &MF : Result.MedFuncs)
        if (MF.MultiReturn.empty() && !MF.SourceParametersBound &&
            (libc::returnsDoubleWord(
                 cNameOfSymbol(MF.Name, Img.Format, Img.Arch),
                 TRI.PointerSize) ||
             (Img.findImportStubAt(MF.Entry) &&
              importReturnsDoubleWord(Img, MF.Entry, TRI.PointerSize))))
          MF.MultiReturn = {{TRI.IntReturnReg, TRI.PointerSize, false},
                            {TRI.IntReturnReg2, TRI.PointerSize, false}};
  }
  recoverSingleRegisterPairs(Img, Result);
}

bool forwardsRegisterResults(const MedOp &Call, const MedOp &Return) {
  if ((Call.Opcode != NdOp::CALL && Call.Opcode != NdOp::INDIR_CALL) ||
      Return.Opcode != NdOp::RETURN || !Return.NumInputs ||
      Return.Inputs[0].Kind != MedVar::Reg)
    return false;
  if (Call.Output.Kind == MedVar::Reg)
    return Return.Inputs[0].RegOff == Call.Output.RegOff;
  return !Call.Output.Size && Call.IsTailCall && Return.IsTailCall &&
         Call.Addr == Return.Addr;
}

std::optional<std::pair<size_t, size_t>>
forwardingCallBefore(const MedFunc &MF, size_t ReturnBlock, size_t ReturnOp,
                     const std::vector<MedReturnReg> &Fields,
                     const TargetRegInfo &TRI) {
  const MedOp &Return = MF.Blocks[ReturnBlock].Ops[ReturnOp];
  if (Return.Opcode != NdOp::RETURN)
    return std::nullopt;
  // The register the RETURN reads holds what it read from the call however
  // often it is written between them, since a call that is not the operation
  // just before the RETURN must have written the very value the RETURN reads
  // (below): `r = g(); h(); return r;` keeps g's result in another register
  // across a thread-local access that writes RAX.  Only a write of another
  // field leaves something else there.
  const std::optional<uint64_t> Returned =
      Return.NumInputs && Return.Inputs[0].Kind == MedVar::Reg
          ? std::optional<uint64_t>(Return.Inputs[0].RegOff)
          : std::nullopt;
  const auto WritesField = [&](const MedVar &Out) {
    return Out.Kind == MedVar::Reg && Out.Size &&
           llvm::any_of(Fields, [&](const MedReturnReg &Field) {
             const uint64_t Bytes = Field.Size ? Field.Size : 8;
             return Field.RegOff != Returned &&
                    Out.RegOff < Field.RegOff + Bytes &&
                    Field.RegOff < Out.RegOff + Out.Size;
           });
  };
  // Whether the callee may change two of the fields, or one that is no
  // scalar's result register.  Otherwise it returns a scalar at most: the
  // rest of the record is what this function left in registers the callee
  // keeps, as GCC does for `t.d = x; t.a = count(p); return t;` where count
  // touches no vector register.  A field the callee keeps does not rule its
  // record out, since `{x, 2 * x}` returns an argument where it came.
  const auto SuppliesRecord = [&](const MedOp &Call) {
    const MedReturnReg *Only = nullptr;
    for (const MedReturnReg &Field : Fields) {
      if (callPreservesRegisterBytes(TRI.TheArch, Call.CallPreservedGPRs,
                                     Field.RegOff, Field.Size ? Field.Size : 8))
        continue;
      if (Only)
        return true;
      Only = &Field;
    }
    return Only && Only->RegOff != TRI.IntReturnReg &&
           Only->RegOff != TRI.FPReturnReg;
  };
  size_t Block = ReturnBlock, Op = ReturnOp;
  for (int Steps = 0;;) {
    const MedBlock &Current = MF.Blocks[Block];
    while (Op > 0) {
      const MedOp &Prior = Current.Ops[--Op];
      if (Prior.Opcode == NdOp::CALL || Prior.Opcode == NdOp::INDIR_CALL) {
        // Past the operation just before the RETURN, the call must leave the
        // very value the RETURN reads.
        const bool Adjacent = Block == ReturnBlock && Op + 1 == ReturnOp;
        if (forwardsRegisterResults(Prior, Return) && SuppliesRecord(Prior) &&
            (Adjacent || (Return.Inputs[0].Id == Prior.Output.Id &&
                          Return.Inputs[0].SSAVer == Prior.Output.SSAVer)))
          return std::pair{Block, Op};
        return std::nullopt;
      }
      if (WritesField(Prior.Output) ||
          ++Steps >= ::neverd::limits::pipeline::kStructReturnForwarderScanOps)
        return std::nullopt;
    }
    if (Current.Preds.size() != 1 || !Current.ExceptionalPreds.empty() ||
        llvm::any_of(Current.Phis, [&](const PhiNode &Phi) {
          return WritesField(Phi.Output);
        }))
      return std::nullopt;
    const auto Pred = llvm::find_if(MF.Blocks, [&](const MedBlock &B) {
      return B.Id == Current.Preds.front();
    });
    if (Pred == MF.Blocks.end())
      return std::nullopt;
    Block = static_cast<size_t>(Pred - MF.Blocks.begin());
    Op = Pred->Ops.size();
  }
}

MedFunc *forwardingCallee(const BinaryImage &Img, const PipelineResult &Result,
                          const std::map<va_t, MedFunc *> &ByEntry,
                          const MedOp &Call, bool *ThroughImport) {
  if (ThroughImport)
    *ThroughImport = false;
  if (Call.NumInputs < 1 || !Call.Inputs[0].isConst())
    return nullptr;
  const va_t Target = Call.Inputs[0].ConstVal;
  if (const std::optional<va_t> Own =
          importOwnRoutine(Img, &Result.CallArgumentSources.get(), Target))
    if (const auto It = ByEntry.find(*Own); It != ByEntry.end()) {
      if (ThroughImport)
        *ThroughImport = true;
      return It->second;
    }
  // Another module's routine keeps the ABI its declaration gives it, which
  // its stub's callers do not override: the stub is no function of this
  // module whose return the forwarder decides.
  if (Call.Opcode != NdOp::CALL || Img.findImportStubAt(Target) ||
      !importCalleeName(Img, Target).empty())
    return nullptr;
  const auto It = ByEntry.find(Target);
  return It == ByEntry.end() ? nullptr : It->second;
}

// Struct-return tail-call forwarder shape propagation: `struct S
// f(args){return g(args);}` lowers at -O2 to a lone `b g` (a tail call), so
// f's RETURN forwards exactly g's return value -- f and g have the SAME
// return shape.  The caller-side remodel above learns f's shape from f's own
// direct callers (`main` extracts f's fields), but g -- reached only through
// f's tail call -- is never the target of a struct-return call site, so its
// shape is still unknown here. Propagate f's proven multi-register shape
// FORWARD into such a callee.  Done BEFORE the body-based recovery below and
// only into a callee whose shape is still unknown, so (a) a directly-called
// callee keeps its own caller-proven shape, and (b) a forwarder-reached
// callee takes its forwarder's exact shape rather than the heuristic body
// scan (which can miss a field -- e.g. recover only 2 of a 3-double HFA, or 0
// of a `{x, 2x}` pair whose first field is the passed-through argument).
// Iterated to a fixpoint so a forwarder chain (f -> mid -> g) propagates all
// the way down, through an import's PLT entry to this image's own routine
// too (forwardingCallee).  64-bit register struct returns only (the
// caller-side remodel is gated to PointerSize==8).
void propagateStructReturnForwarderShapes(const BinaryImage &Img,
                                          PipelineResult &Result) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  if (TRI.PointerSize == 8) {
    auto IsCompatibleSubset = [](const std::vector<MedReturnReg> &Subset,
                                 const std::vector<MedReturnReg> &Shape) {
      if (Subset.size() >= Shape.size())
        return false;
      size_t ShapeIdx = 0;
      for (const MedReturnReg &Field : Subset) {
        while (ShapeIdx < Shape.size() &&
               (Field.RegOff != Shape[ShapeIdx].RegOff ||
                Field.Size != Shape[ShapeIdx].Size ||
                Field.IsFP != Shape[ShapeIdx].IsFP))
          ++ShapeIdx;
        if (ShapeIdx == Shape.size())
          return false;
        ++ShapeIdx;
      }
      return true;
    };
    std::map<va_t, MedFunc *> ByEntry;
    for (auto &MF : Result.MedFuncs)
      ByEntry[MF.Entry] = &MF;
    bool Changed = true;
    while (Changed) {
      Changed = false;
      for (auto &MF : Result.MedFuncs) {
        if (MF.MultiReturn.size() < 2)
          continue;
        for (size_t B = 0; B < MF.Blocks.size(); ++B) {
          bool Found = false;
          for (size_t R = 0; R < MF.Blocks[B].Ops.size(); ++R) {
            const auto Forwarded =
                forwardingCallBefore(MF, B, R, MF.MultiReturn, TRI);
            if (!Forwarded)
              continue;
            const auto &Op = MF.Blocks[Forwarded->first].Ops[Forwarded->second];
            if (!Op.NumInputs || !Op.Inputs[0].isConst())
              continue;
            bool ThroughImport = false;
            MedFunc *Callee =
                forwardingCallee(Img, Result, ByEntry, Op, &ThroughImport);
            // Through an import's entry the shape comes from the entry's
            // callers, which read what the routine left in the integer return
            // registers: no call keeps them for its caller, so a read there
            // is of a result.  A shape with a floating field is no such
            // evidence: libgcc's __divtf3 returns a float128 in XMM0, yet its
            // entry's callers gave it {RAX, XMM0}.
            const bool Confirmed =
                !ThroughImport ||
                llvm::none_of(MF.MultiReturn,
                              [](const MedReturnReg &F) { return F.IsFP; });
            if (Callee && Confirmed &&
                (Callee->MultiReturn.empty() ||
                 IsCompatibleSubset(Callee->MultiReturn, MF.MultiReturn))) {
              Callee->MultiReturn = MF.MultiReturn;
              Changed = true;
            }
            Found = true;
            break;
          }
          if (Found)
            break;
        }
      }
    }
  }
}

/// Whether \p MF returns a whole vector in its FP return register: a RETURN
/// whose closest write to the register since the last call is a genuine
/// 16-byte value.  With \p NoIntegerResult, that RETURN's block also neither
/// writes an integer return register nor leaves a call's integer result there
/// (see the body-only use below).
static bool returnsWholeVector(const MedFunc &MF, const TargetRegInfo &TRI,
                               bool NoIntegerResult) {
  if (TRI.FPReturnRegs.empty())
    return false;
  const uint64_t V0 = TRI.FPReturnRegs.front();
  std::map<std::pair<int, int>, const MedOp *> Defs;
  for (const auto &Blk : MF.Blocks)
    for (const auto &O : Blk.Ops)
      if (O.Output.Id >= 0)
        Defs[{O.Output.Id, O.Output.SSAVer}] = &O;
  // True iff \p V (traced through COPY chains) is a genuine >=16-byte
  // value -- a real vector -- rather than a zero-extended <=8-byte
  // scalar (an `INT_ZEXT Qn <- Dn` HFA element / scalar FP).
  auto isWideVec = [&](MedVar V) -> bool {
    for (int Depth = 0;
         Depth < ::neverd::limits::pipeline::
                     kPipelineStructReturnsWholeVectorIsWideVecDepthLimit;
         ++Depth) {
      if (V.Kind == MedVar::Const)
        return false;
      auto It = Defs.find({V.Id, V.SSAVer});
      if (It == Defs.end())
        return V.Size >= 16;
      const MedOp *D = It->second;
      if (D->Opcode == NdOp::INT_ZEXT)
        return false; // zero-extended scalar/HFA element, high 64 = 0
      if (D->Opcode == NdOp::COPY && D->NumInputs >= 1) {
        V = D->Inputs[0];
        continue;
      }
      return D->Output.Size >= 16; // CONCAT / LOAD / NEON real 16 bytes
    }
    return false;
  };
  bool WideVecRet = false;
  for (const auto &Blk : MF.Blocks) {
    int RetIdx = -1;
    for (size_t I = 0; I < Blk.Ops.size(); ++I)
      if (Blk.Ops[I].Opcode == NdOp::RETURN) {
        RetIdx = static_cast<int>(I);
        break;
      }
    if (RetIdx < 0)
      continue;
    const MedOp *V0Write = nullptr;
    bool GPWritten = false;
    bool GPLiveFromCall = false;
    for (int J = RetIdx - 1; J >= 0; --J) {
      const auto &O = Blk.Ops[J];
      if (O.Opcode == NdOp::CALL || O.Opcode == NdOp::INDIR_CALL) {
        // The function's live return may be THIS call's own GP result,
        // left in the GP return register and not overwritten before the
        // RETURN -- a `p = malloc(n); /* fill *p with NEON q-register
        // stores */ return p;` tail.  The V0 writes after the call are
        // then dead memcpy scratch (the loaded init data on its way to
        // memory), not a vector return; without this the pointer return
        // is mistyped <2 x i64> and the caller dereferences garbage.
        if (!GPWritten && O.Output.Kind == MedVar::Reg)
          for (uint64_t IR : TRI.IntReturnRegs)
            if (O.Output.RegOff == IR)
              GPLiveFromCall = true;
        break;
      }
      if (O.Output.Kind != MedVar::Reg || O.Output.Size == 0)
        continue;
      bool SelfCopy = O.Opcode == NdOp::COPY && O.NumInputs >= 1 &&
                      O.Inputs[0].Kind == MedVar::Reg &&
                      O.Inputs[0].RegOff == O.Output.RegOff;
      if (SelfCopy)
        continue;
      if (O.Output.RegOff == V0 && !V0Write)
        V0Write = &O;
      for (uint64_t IR : TRI.IntReturnRegs)
        if (O.Output.RegOff == IR)
          GPWritten = true;
    }
    if (V0Write && (!NoIntegerResult || (!GPWritten && !GPLiveFromCall)) &&
        isWideVec(V0Write->Output)) {
      WideVecRet = true;
      break;
    }
  }
  return WideVecRet;
}

// A whole vector returned in the FP return register: an x86-64 `__m128` or
// `{float, float}` packed in xmm0, a NEON vector in V0.  The type pass types
// only a scalar float's return, and a body alone cannot tell a returned
// vector from a vector operation's leftover, so a direct caller must read the
// register after the call (modelCallFPReturn bound the call's result to it)
// while none reads an integer result from it.  An integer register the
// callee writes before such a RETURN is then its scratch.
void recoverVectorReturnFromCallers(const BinaryImage &Img,
                                    PipelineResult &Result) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  if (!TRI.hasFPReturnReg() || !TRI.isVectorReg(TRI.FPReturnReg) ||
      TRI.ReturnsFPInX87)
    return;
  const auto DirectResult = [](const MedOp &Op) {
    return !Op.SourceCallHint && Op.Opcode == NdOp::CALL && Op.NumInputs &&
           Op.Inputs[0].isConst() && Op.Output.Kind == MedVar::Reg;
  };
  // The integer-read veto matters only if some call can supply the positive
  // vector evidence. Avoid indexing every SSA use in an integer-only image.
  if (llvm::none_of(Result.MedFuncs, [&](const MedFunc &Caller) {
        return llvm::any_of(Caller.Blocks, [&](const MedBlock &Block) {
          return llvm::any_of(Block.Ops, [&](const MedOp &Op) {
            return DirectResult(Op) && Op.Output.RegOff == TRI.FPReturnReg;
          });
        });
      }))
    return;
  std::set<va_t> ReadAsVector, ReadAsInteger;
  for (const auto &Caller : Result.MedFuncs) {
    std::set<std::pair<int, int>> Read;
    for (const auto &Blk : Caller.Blocks) {
      for (const auto &Op : Blk.Ops)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          Read.insert({Op.Inputs[I].Id, Op.Inputs[I].SSAVer});
      for (const auto &Phi : Blk.Phis)
        for (const auto &Arg : Phi.Args)
          Read.insert({Arg.second.Id, Arg.second.SSAVer});
    }
    for (const auto &Blk : Caller.Blocks)
      for (const auto &Op : Blk.Ops) {
        if (!DirectResult(Op) || !Read.count({Op.Output.Id, Op.Output.SSAVer}))
          continue;
        if (Op.Output.RegOff == TRI.FPReturnReg)
          ReadAsVector.insert(Op.Inputs[0].ConstVal);
        else if (llvm::is_contained(TRI.IntReturnRegs, Op.Output.RegOff))
          ReadAsInteger.insert(Op.Inputs[0].ConstVal);
      }
  }
  for (auto &MF : Result.MedFuncs)
    if (!MF.SourceTypeHint && !MF.SourceParametersBound &&
        MF.MultiReturn.empty() && !MF.FPReturnViaX87 &&
        !MF.ReturnsVectorRegister &&
        !(MF.ReturnType && MF.ReturnType->Kind == NdTypeKind::Float) &&
        ReadAsVector.count(MF.Entry) && !ReadAsInteger.count(MF.Entry) &&
        returnsWholeVector(MF, TRI, /*NoIntegerResult=*/false)) {
      MF.ReturnType =
          isPowerPC(Img.Arch) ? ppc::byteVectorType() : NdType::makeFloat(16);
      MF.ReturnsVectorRegister = true;
    }
}

// The type pass types a `{float, float}` packed in xmm0 as the scalar its
// first lane is, which the recovery above then leaves alone.  A C function
// of that type returns the scalar's bytes only, so a direct caller that
// reads the register's other bytes after the call would read nothing of
// what the callee left there.  Such a callee returns the whole register.
//
// A caller reads those bytes when one of them reaches an operation that is
// no transport of bytes (a copy, a slice, a concatenation, a join): a
// scalar operation that keeps its register's upper lanes only carries them
// along.  A function that returns its whole register reads every byte it
// leaves there, so the proof repeats until no callee changes.
void recoverPackedScalarReturnFromCallers(const BinaryImage &Img,
                                          PipelineResult &Result) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  if (!TRI.hasFPReturnReg() || !TRI.isVectorReg(TRI.FPReturnReg) ||
      TRI.ReturnsFPInX87)
    return;
  // The scalar bytes of each callee the type pass typed so.
  std::map<va_t, uint16_t> Scalars;
  for (const auto &MF : Result.MedFuncs)
    if (!MF.SourceTypeHint && !MF.SourceParametersBound &&
        MF.MultiReturn.empty() && !MF.FPReturnViaX87 &&
        !MF.ReturnsVectorRegister && MF.ReturnType &&
        MF.ReturnType->Kind == NdTypeKind::Float &&
        MF.ReturnType->Size <= sizeof(double) &&
        returnsWholeVector(MF, TRI, /*NoIntegerResult=*/false))
      Scalars.emplace(MF.Entry, MF.ReturnType->Size);
  if (Scalars.empty())
    return;
  using Key = std::pair<int, int>;
  const auto Bytes = [](uint16_t Size) {
    return Size >= 64 ? ~uint64_t{0} : (uint64_t{1} << Size) - 1;
  };
  struct Use {
    const MedOp *Op = nullptr;
    const PhiNode *Phi = nullptr;
  };
  struct CallerFacts {
    const MedFunc *Function = nullptr;
    std::map<Key, std::vector<Use>> Uses;
    /// The direct calls whose result the scalar-typed callee leaves in the
    /// FP return register.
    std::vector<const MedOp *> Calls;
    /// The values the FP return register holds at a RETURN, or every value
    /// of it where a RETURN's own block does not say (ReturnsAny).
    std::set<Key> Returned;
    bool ReturnsAny = false;
  };
  std::vector<CallerFacts> Callers;
  std::set<va_t> ReadAsInteger;
  for (const auto &Caller : Result.MedFuncs) {
    CallerFacts Facts;
    Facts.Function = &Caller;
    for (const auto &Blk : Caller.Blocks)
      for (const auto &Op : Blk.Ops) {
        if (Op.SourceCallHint || Op.Opcode != NdOp::CALL || Op.NumInputs < 1 ||
            !Op.Inputs[0].isConst() || Op.Output.Kind != MedVar::Reg)
          continue;
        const auto Callee = Scalars.find(Op.Inputs[0].ConstVal);
        if (Callee == Scalars.end())
          continue;
        if (Op.Output.RegOff == TRI.FPReturnReg &&
            Op.Output.Size > Callee->second)
          Facts.Calls.push_back(&Op);
        else if (llvm::is_contained(TRI.IntReturnRegs, Op.Output.RegOff))
          ReadAsInteger.insert(Callee->first);
      }
    if (Facts.Calls.empty())
      continue;
    for (const auto &Blk : Caller.Blocks) {
      const auto Return = llvm::find_if(
          Blk.Ops, [](const MedOp &Op) { return Op.Opcode == NdOp::RETURN; });
      if (Return != Blk.Ops.end()) {
        const auto IsResult = [&](const MedVar &Value) {
          return Value.Kind == MedVar::Reg && Value.Size != 0 &&
                 Value.RegOff == TRI.FPReturnReg;
        };
        const MedVar *Last = nullptr;
        for (auto Op = Blk.Ops.begin(); Op != Return; ++Op)
          if (IsResult(Op->Output))
            Last = &Op->Output;
        for (const auto &Phi : Blk.Phis)
          if (!Last && IsResult(Phi.Output))
            Last = &Phi.Output;
        if (Last)
          Facts.Returned.insert({Last->Id, Last->SSAVer});
        else
          Facts.ReturnsAny = true;
      }
      for (const auto &Phi : Blk.Phis)
        for (const auto &Arg : Phi.Args)
          if (!Arg.second.isConst())
            Facts.Uses[{Arg.second.Id, Arg.second.SSAVer}].push_back(
                {nullptr, &Phi});
      for (const auto &Op : Blk.Ops)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (!Op.Inputs[I].isConst())
            Facts.Uses[{Op.Inputs[I].Id, Op.Inputs[I].SSAVer}].push_back(
                {&Op, nullptr});
    }
    Callers.push_back(std::move(Facts));
  }
  if (Callers.empty())
    return;
  std::map<va_t, MedFunc *> ByEntry;
  for (auto &MF : Result.MedFuncs)
    ByEntry.emplace(MF.Entry, &MF);
  const auto TakesDoubles = [&](const MedOp &Call) {
    return Call.Opcode == NdOp::CALL && Call.NumInputs &&
           Call.Inputs[0].isConst() &&
           !ByEntry.count(Call.Inputs[0].ConstVal) &&
           importIsVariadic(Img, Call.Inputs[0].ConstVal);
  };
  // Whether a byte of \p Result beyond \p Scalar reaches a read in
  // \p Caller.
  size_t Budget = ::neverd::limits::pipeline::kPipelineHighIRSourceWorkBudget;
  const auto ReadsBeyond = [&](const CallerFacts &Caller, const MedVar &Result,
                               uint16_t Scalar) {
    std::map<Key, uint64_t> Carried;
    std::vector<MedVar> Pending;
    const auto Carry = [&](const MedVar &Value, uint64_t Mask) {
      Mask &= Bytes(Value.Size);
      uint64_t &Known = Carried[{Value.Id, Value.SSAVer}];
      if ((Known | Mask) == Known)
        return;
      Known |= Mask;
      Pending.push_back(Value);
    };
    Carry(Result, ~Bytes(Scalar));
    while (!Pending.empty()) {
      // An exhausted proof reads them: the callee then returns them all.
      if (!Budget)
        return true;
      --Budget;
      const MedVar Value = Pending.back();
      Pending.pop_back();
      const uint64_t Mask = Carried[{Value.Id, Value.SSAVer}];
      // A function that returns its whole FP register reads what it leaves
      // in it.
      if (Caller.Function->ReturnsVectorRegister && Value.Kind == MedVar::Reg &&
          Value.RegOff == TRI.FPReturnReg &&
          (Caller.ReturnsAny ||
           Caller.Returned.count({Value.Id, Value.SSAVer})))
        return true;
      const auto Users = Caller.Uses.find({Value.Id, Value.SSAVer});
      if (Users == Caller.Uses.end())
        continue;
      for (const Use &User : Users->second) {
        if (User.Phi) {
          Carry(User.Phi->Output, Mask);
          continue;
        }
        const MedOp &Op = *User.Op;
        const auto Is = [&](unsigned Input) {
          return Input < Op.NumInputs && !Op.Inputs[Input].isConst() &&
                 Op.Inputs[Input].Id == Value.Id &&
                 Op.Inputs[Input].SSAVer == Value.SSAVer;
        };
        switch (Op.Opcode) {
        case NdOp::COPY:
        case NdOp::INT_ZEXT:
          if (Op.NumInputs != 1)
            return true;
          Carry(Op.Output, Mask);
          continue;
        case NdOp::SUBBYTES:
          if (Op.NumInputs != 2 || !Is(0) || !Op.Inputs[1].isConst())
            return true;
          Carry(Op.Output, Op.Inputs[1].ConstVal >= 64
                               ? 0
                               : Mask >> Op.Inputs[1].ConstVal);
          continue;
        case NdOp::CONCAT:
          // The high part above the low part.
          if (Op.NumInputs != 2 || Op.Inputs[1].Size >= 64)
            return true;
          if (Is(1))
            Carry(Op.Output, Mask & Bytes(Op.Inputs[1].Size));
          if (Is(0))
            Carry(Op.Output, Mask << Op.Inputs[1].Size);
          continue;
        case NdOp::CALL:
        case NdOp::INDIR_CALL: {
          // A callee reads the bytes of a vector argument its summary says.
          bool Read = false;
          for (unsigned I = 0; I < Op.NumInputs && !Read; ++I)
            if (Is(I)) {
              const uint16_t Width = I && TakesDoubles(Op)
                                         ? uint16_t{sizeof(double)}
                                         : Op.vectorArgumentWidth(I);
              Read = !Width || (Mask & Bytes(Width)) != 0;
            }
          if (Read)
            return true;
          continue;
        }
        default:
          return true;
        }
      }
    }
    return false;
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const CallerFacts &Caller : Callers)
      for (const MedOp *Call : Caller.Calls) {
        const va_t Entry = Call->Inputs[0].ConstVal;
        const auto Callee = Scalars.find(Entry);
        if (Callee == Scalars.end() || ReadAsInteger.count(Entry) ||
            !ReadsBeyond(Caller, Call->Output, Callee->second))
          continue;
        MedFunc &MF = *ByEntry.at(Entry);
        MF.ReturnType = NdType::makeFloat(16);
        MF.ReturnsVectorRegister = true;
        Scalars.erase(Callee);
        Changed = true;
      }
  }
}

// A function reached ONLY through a function pointer is never the target of a
// direct CALL, so the caller-side struct-return remodel above never learns
// its multi-register return shape (an indirect call site cannot name its
// callee). Recover it from the callee's own body instead: clang's by-value
// small-struct return loads each field into its return register straight-line
// before RETURN
// (`ldr x0,[..]; ldr x1,[..]; ret` for a GP struct; `ldr d0; ldr d1; ret` for
// a 2-double HFA).  A candidate return register (x0:x1, or the HFA v0..v3) is
// a genuine return field when, before a RETURN with no intervening call, it
// is written by a value op (not a live-in self-copy) whose result is LIVE-OUT
// -- not read again before the RETURN.  The live-out test is what separates a
// real field from an FP scratch register: a `double f(double a,double
// b){return a*b;}` reloads b into d1 and then CONSUMES it in the multiply (d1
// is read after its last write), so d1 is not a field; a 2-double HFA leaves
// d0 and d1 untouched after loading them, so both are fields.  AArch64
// returns a small aggregate either all-GP or all-HFA, never mixed (a mixed
// live-out set is a scalar FP return plus the lifter's dead integer
// placeholder), so a mixed set is rejected.  declareFunc then emits the
// aggregate return ({i64,i64} / {double,double} / {float,float}) and the
// indirect call site (modeled by modelCallStructReturn for INDIR_CALL) reads
// every field.  Gated to AArch64 (the x86-64 RAX/RDX overlap with div/mul
// byproducts is handled on the direct-call path's redefine tracking) and to
// functions WITHOUT an already recovered MultiReturn (a directly-called
// struct returner keeps the proven Pipeline- propagated shape).
std::set<va_t> forwardedRecordCallees(const MedFunc &Function,
                                      llvm::ArrayRef<MedReturnReg> Shape,
                                      unsigned ScanOps) {
  using Key = std::tuple<MedVar::VarKind, int, int>;
  const auto Identity = [](const MedVar &V) -> Key {
    return {V.Kind, V.Id, V.SSAVer};
  };
  std::map<Key, const MedOp *> Definitions;
  std::map<uint32_t, const MedOp *> Calls;
  for (const MedBlock &Block : Function.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Output.Size && Op.Output.Kind != MedVar::Const)
        Definitions.emplace(Identity(Op.Output), &Op);
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        Calls.emplace(Op.CallSiteId, &Op);
    }
  std::map<Key, uint32_t> Clobbers;
  for (const MedCallClobber &Clobber : Function.CallClobbers)
    Clobbers.emplace(Identity(Clobber.Value), Clobber.CallSiteId);
  std::set<va_t> Callees;
  // The routine a direct call at \p Site reaches.
  const auto Note = [&](const MedOp &Call) {
    if (Call.Opcode == NdOp::CALL && Call.NumInputs >= 1 &&
        Call.Inputs[0].isConst())
      Callees.insert(Call.Inputs[0].ConstVal);
  };
  // Where \p Value comes from, through copies: a call's clobber names it.
  const auto Trace = [&](MedVar Value) {
    for (unsigned Steps = 0; Steps < ScanOps; ++Steps) {
      if (const auto Clobber = Clobbers.find(Identity(Value));
          Clobber != Clobbers.end()) {
        if (const auto Call = Calls.find(Clobber->second); Call != Calls.end())
          Note(*Call->second);
        return;
      }
      const auto Definition = Definitions.find(Identity(Value));
      if (Definition == Definitions.end() ||
          Definition->second->Opcode != NdOp::COPY ||
          Definition->second->NumInputs != 1)
        return;
      Value = Definition->second->Inputs[0];
    }
  };
  std::map<int, const MedBlock *> ById;
  for (const MedBlock &Block : Function.Blocks)
    ById.emplace(Block.Id, &Block);
  for (const MedBlock &Return : Function.Blocks)
    for (size_t At = 0; At < Return.Ops.size(); ++At) {
      if (Return.Ops[At].Opcode != NdOp::RETURN)
        continue;
      for (const MedReturnReg &Field : Shape) {
        const uint64_t Bytes = Field.Size ? Field.Size : 8;
        // Follow every ordinary predecessor within the scan budget. An
        // atomic retry loop can preserve both results of the earlier call.
        // These are only candidates. returnsStructFields must still prove
        // the definitions along every returning path.
        std::set<int> Seen;
        std::vector<std::pair<const MedBlock *, size_t>> Work{{&Return, At}};
        unsigned Steps = 0;
        while (!Work.empty() && Steps < ScanOps) {
          auto [Block, Op] = Work.back();
          Work.pop_back();
          if (!Seen.insert(Block->Id).second)
            continue;
          bool Done = false;
          while (Op > 0 && !Done && Steps++ < ScanOps) {
            const MedOp &Prior = Block->Ops[--Op];
            if (Prior.Opcode == NdOp::CALL ||
                Prior.Opcode == NdOp::INDIR_CALL) {
              Note(Prior);
              Done = true;
            } else if (Prior.Output.Kind == MedVar::Reg && Prior.Output.Size &&
                       Prior.Output.RegOff < Field.RegOff + Bytes &&
                       Field.RegOff < Prior.Output.RegOff + Prior.Output.Size) {
              Trace(Prior.Output);
              Done = true;
            }
          }
          if (!Done && Block->ExceptionalPreds.empty())
            for (int Pred : Block->Preds)
              if (auto It = ById.find(Pred); It != ById.end())
                Work.emplace_back(It->second, It->second->Ops.size());
        }
      }
    }
  Callees.erase(Function.Entry);
  return Callees;
}

// The body of a dead weak implementation can survive without a symbol or
// any references to it. Keep the ordinary scratch-register rule: a leaf
// alone is never evidence. Look for a caller only after both return words
// have independent full-width definitions and there is no other work.
static bool recoverTypedKernelPair(const BinaryImage &Image,
                                   const PipelineResult &Result,
                                   const LowFunc &Low, MedFunc &Med,
                                   const TargetRegInfo &TRI,
                                   const DebugContext *Dbg) {
  if (Low.Blocks.size() != 1 || Med.SourceParametersBound ||
      Med.SourceTypeHint || Med.DoesNotReturn || !Low.hasCompleteLiftCoverage())
    return false;
  const auto &Block = Low.Blocks.front();
  if (Block.StartAddr != Low.Entry ||
      Block.EndAddr != Low.Entry + Low.OriginalSize || Block.Ops.empty() ||
      Block.Ops.back().Opcode != NdOp::RETURN)
    return false;
  if (Low.OriginalSize == 16) {
    const auto *Start = Image.readVA(Low.Entry, 4);
    if (!Start || readLE<uint32_t>(Start) != aarch64::kBTI_C)
      return false;
  }
  const MedReturnReg Pair[] = {
      {TRI.IntReturnReg, TRI.PointerSize, false},
      {secondIntegerResultRegister(TRI), TRI.PointerSize, false}};
  unsigned Count = 0;
  for (const auto &Op : Block.Ops) {
    if (Op.Addr < Block.EndAddr - 12 || Op.Opcode == NdOp::RETURN)
      continue;
    if (Count == 2 || Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
        !Op.Inputs[0].isConst() || !Op.Output.isReg() ||
        Op.Output.Size != TRI.PointerSize ||
        Op.Output.Offset != Pair[Count].RegOff)
      return false;
    ++Count;
  }
  if (Count != 2 ||
      !returnsStructFields(Med, Pair, Image.Arch, Image.abiFormat(), false))
    return false;
  // DWARF can still name the discarded implementation. Its declaration
  // must describe this exact body and the same two complete register words;
  // display names and the size of a record do not establish that layout.
  TypeRef Declared;
  if (Image.isELF() && Dbg) {
    const auto Function = Dbg->resolveFunction(Low.Entry);
    if (Function && Function->ReturnType) {
      if (Function->Addr != Low.Entry || Function->Size != Low.OriginalSize ||
          !Function->PlatformConvention || Function->IsVariadic ||
          !Function->Params.empty() || Function->NoReturn ||
          !isAAPCS64WordPairRecord(Function->ReturnType))
        return false;
      const auto State = Dbg->resolveAuthenticatedReturnValueState(Low.Entry);
      if (State.Kind != AuthenticatedReturnKind::Aggregate ||
          State.Size != Function->ReturnType->Size)
        return false;
      Declared = Function->ReturnType;
    }
  }
  if ((!Declared && !isSynthesizedFuncName(Low.Name)) ||
      !observedTypedKernelPair(Image, Result, Low, Pair))
    return false;
  if (Declared)
    Med.ReturnType = std::move(Declared);
  Med.MultiReturn.assign(std::begin(Pair), std::end(Pair));
  return true;
}

void recoverStructReturnFromBody(const BinaryImage &Img, PipelineResult &Result,
                                 StructReturnEvidence Evidence,
                                 const DebugContext *Dbg) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  struct RetCand {
    uint64_t RegOff;
    bool IsFP;
  };
  std::vector<RetCand> Cands;
  for (uint64_t R : TRI.IntReturnRegs)
    Cands.push_back({R, false});
  for (uint64_t R : TRI.FPReturnRegs)
    Cands.push_back({R, true});
  if (Img.Arch == Arch::AArch64 && Cands.size() >= 2) {
    std::map<va_t, const LowFunc *> LowByEntry;
    for (const auto &LF : Result.LowFuncs)
      LowByEntry.emplace(LF.Entry, &LF);

    // A direct caller that reads V1.. after the call reads registers that only
    // the callee can have defined, so it has observed a homogeneous
    // floating-point aggregate returned in V0..Vn, not one vector in V0.
    // modelCallStructReturn left that evidence as a candidate because a field
    // is an implicit call clobber.  Keep a shape only when every such caller
    // agrees on it and it names consecutive FP return registers of one width.
    std::map<va_t, std::vector<MedReturnReg>> CallerHFAShapes;
    std::set<va_t> ConflictingCallerShapes;
    // Targets with a caller that read the first word as well.
    std::set<va_t> FirstWordObserved;
    for (const auto &Caller : Result.MedFuncs)
      for (const MedStructReturnCandidate &Candidate :
           Caller.StructReturnCandidates) {
        const MedOp *Call = nullptr;
        for (const auto &Blk : Caller.Blocks)
          for (const auto &Op : Blk.Ops)
            if (Op.CallSiteId == Candidate.CallSiteId &&
                (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL))
              Call = &Op;
        if (!Call || Call->Opcode != NdOp::CALL || Call->NumInputs < 1 ||
            !Call->Inputs[0].isConst())
          continue;
        std::vector<MedReturnReg> Shape;
        bool Complete = Candidate.Fields.size() >= 2 &&
                        Candidate.Fields.size() <= TRI.FPReturnRegs.size();
        for (size_t I = 0; Complete && I < Candidate.Fields.size(); ++I) {
          const MedVar &Field = Candidate.Fields[I];
          Complete = Field.RegOff == TRI.FPReturnRegs[I] &&
                     (Field.Size == 4 || Field.Size == 8) &&
                     Field.Size == Candidate.Fields.front().Size;
          Shape.push_back({Field.RegOff, Field.Size, /*IsFP=*/true});
        }
        // The integer return registers a caller reads in order are the
        // fields of a non-HFA record.  Each holds eight of its bytes, as if
        // loaded by LDP, though the caller may read only the low word.
        if (!Complete) {
          Shape.clear();
          Complete = Candidate.Fields.size() >= 2 &&
                     Candidate.Fields.size() <= TRI.IntReturnRegs.size();
          for (size_t I = 0; Complete && I < Candidate.Fields.size(); ++I) {
            const MedVar &Field = Candidate.Fields[I];
            Complete = Field.RegOff == TRI.IntReturnRegs[I] &&
                       (Field.Size == 4 || Field.Size == 8);
            Shape.push_back({Field.RegOff, TRI.PointerSize, /*IsFP=*/false});
          }
        }
        if (!Complete)
          continue;
        const va_t Target = Call->Inputs[0].ConstVal;
        if (!Candidate.HasUnobservedFields)
          FirstWordObserved.insert(Target);
        auto [It, Inserted] = CallerHFAShapes.emplace(Target, Shape);
        if (!Inserted &&
            !std::equal(It->second.begin(), It->second.end(), Shape.begin(),
                        Shape.end(),
                        [](const MedReturnReg &A, const MedReturnReg &B) {
                          return A.RegOff == B.RegOff && A.Size == B.Size &&
                                 A.IsFP == B.IsFP;
                        }))
          ConflictingCallerShapes.insert(Target);
      }
    // So does a call whose X0:X1 a later call takes where they lie: the
    // routine it calls takes that shape, which its body or a forwarded
    // record still proves (inPlaceRecordCalls).
    std::set<va_t> Routines;
    for (const auto &MF : Result.MedFuncs)
      Routines.insert(MF.Entry);
    for (const auto &Caller : Result.MedFuncs)
      for (const InPlaceRecordCall &Taken : inPlaceRecordCalls(
               Caller, Result.CallEntryReadGPRs.get(), TRI, Img.abiFormat())) {
        const va_t Target = Taken.Call->Inputs[0].ConstVal;
        if (Taken.Call->SourceCallHint || !Routines.count(Target))
          continue;
        const std::vector<MedReturnReg> Shape{
            {TRI.IntReturnRegs[0], TRI.PointerSize, false},
            {TRI.IntReturnRegs[1], TRI.PointerSize, false}};
        auto [It, Inserted] = CallerHFAShapes.emplace(Target, Shape);
        if (!Inserted &&
            !std::equal(It->second.begin(), It->second.end(), Shape.begin(),
                        Shape.end(),
                        [](const MedReturnReg &A, const MedReturnReg &B) {
                          return A.RegOff == B.RegOff && A.Size == B.Size &&
                                 A.IsFP == B.IsFP;
                        }))
          ConflictingCallerShapes.insert(Target);
        if (Taken.FirstWordRead)
          FirstWordObserved.insert(Target);
      }
    for (va_t Target : ConflictingCallerShapes)
      CallerHFAShapes.erase(Target);

    bool Proved = false;
    for (auto &MF : Result.MedFuncs) {
      if (!MF.MultiReturn.empty())
        continue;
      if (auto Shape = CallerHFAShapes.find(MF.Entry);
          Shape != CallerHFAShapes.end() &&
          returnsStructFields(MF, Shape->second, Img.Arch, Img.abiFormat(),
                              FirstWordObserved.count(MF.Entry) != 0)) {
        MF.MultiReturn = Shape->second;
        Proved = true;
        continue;
      }
      if (Img.AArch64LinuxKernel &&
          (MF.OriginalSize == 12 || MF.OriginalSize == 16) &&
          !CallerHFAShapes.count(MF.Entry) &&
          !ConflictingCallerShapes.count(MF.Entry) &&
          !Result.CallPrototypeArguments.count(MF.Entry)) {
        if (auto It = LowByEntry.find(MF.Entry);
            It != LowByEntry.end() &&
            recoverTypedKernelPair(Img, Result, *It->second, MF, TRI, Dbg)) {
          Proved = true;
          continue;
        }
      }
      if (MF.Blocks.size() >= 3 && isRustMangledName(MF.Name) &&
          !CallerHFAShapes.count(MF.Entry) &&
          !ConflictingCallerShapes.count(MF.Entry) &&
          !Result.CallPrototypeArguments.count(MF.Entry) &&
          !Result.CallUserPrototypes.count(MF.Entry) &&
          recoverJoinedTaggedPair(MF, TRI, Img.abiFormat())) {
        Proved = true;
        continue;
      }
      if (Evidence == StructReturnEvidence::Callers)
        continue;
      const LowFunc *LF = nullptr;
      if (auto It = LowByEntry.find(MF.Entry); It != LowByEntry.end())
        LF = It->second;

      // A single 128-bit vector returned by value in V0 (a NEON `int32x4` /
      // `float __attribute__((vector_size(16)))`): the callee assembles the
      // whole 16-byte value into V0 with REAL data in the high 64 bits and
      // returns it, unlike a 2..4 element HFA which puts each element in its
      // own D/S register.  The HFA recovery below would pair the wide V0 with
      // a stale V1 (often a reloaded argument register) into a bogus
      // {double,double}, silently corrupting lanes 2-3.  The discriminator is
      // the high-64 content, NOT the bare write width: the lifter models
      // every `ldr d0` (an 8-byte HFA element) as `INT_ZEXT Q0 <- d` -- also
      // a 16-byte V0 write, but a zero-extension whose high 64 bits are 0.  A
      // genuine vector instead reaches V0 through a CONCAT lane-assembly /
      // 16-byte LOAD / NEON op (real high lanes).  Detect the latter before a
      // RETURN with no genuine GP-return-register write (a pure FP/vector
      // return, so not an __int128 returned in X0:X1 that clang stages
      // through V0 at the call site) and type the function as a 16-byte
      // vector return; the emitter's fpAbiType lowers it to a <2 x i64>
      // return carrying all 16 bytes (V0 read whole).
      if (returnsWholeVector(MF, TRI, /*NoIntegerResult=*/true)) {
        MF.ReturnType = NdType::makeFloat(16);
        MF.ReturnsVectorRegister = true;
        continue; // single vector return, not a multi-register HFA
      }

      std::vector<MedReturnReg> Fields;
      for (const auto &Blk : MF.Blocks) {
        const LowBlock *LowBlk = nullptr;
        if (LF)
          for (const auto &B : LF->Blocks)
            if (B.Id == Blk.Id && B.StartAddr == Blk.StartAddr) {
              LowBlk = &B;
              break;
            }
        int RetIdx = -1;
        for (size_t I = 0; I < Blk.Ops.size(); ++I)
          if (Blk.Ops[I].Opcode == NdOp::RETURN) {
            RetIdx = static_cast<int>(I);
            break;
          }
        if (RetIdx < 0)
          continue;
        std::vector<MedReturnReg> BlkFields;
        for (const auto &C : Cands) {
          // Last genuine (non-self-copy) write to this return register before
          // the RETURN, plus its natural element width.  A Q-register zero
          // extension (size 16) is the lifter's normalization of a D/S write,
          // not the field width, so the element size takes the widest write
          // that still fits a single field (<= 8 bytes).
          int WIdx = -1;
          uint16_t ElemSz = 0;
          for (int J = RetIdx - 1; J >= 0; --J) {
            const auto &O = Blk.Ops[J];
            if (O.Opcode == NdOp::CALL || O.Opcode == NdOp::INDIR_CALL)
              break;
            if (O.Output.Kind != MedVar::Reg || O.Output.Size == 0 ||
                O.Output.RegOff != C.RegOff)
              continue;
            bool SelfCopy = O.Opcode == NdOp::COPY && O.NumInputs >= 1 &&
                            O.Inputs[0].Kind == MedVar::Reg &&
                            O.Inputs[0].RegOff == O.Output.RegOff;
            if (SelfCopy)
              continue;
            if (WIdx < 0)
              WIdx = J;
            if (O.Output.Size <= 8)
              ElemSz = std::max(ElemSz, O.Output.Size);
          }
          if (WIdx < 0)
            continue;
          // Live-out test: the last write's value must not be read again
          // before the RETURN (an FP scratch multiplicand is read by its
          // consumer).
          bool Consumed = false;
          for (int J = WIdx + 1; J < RetIdx && !Consumed; ++J) {
            const auto &O = Blk.Ops[J];
            // The lifter emits architectural flag calculations after the
            // value-producing instruction.  Those reads describe side effects
            // of the write; they do not consume the register's returned value.
            if (O.Output.Kind == MedVar::Flag && O.Addr == Blk.Ops[WIdx].Addr)
              continue;
            for (uint8_t K = 0; K < O.NumInputs; ++K)
              if (O.Inputs[K] == Blk.Ops[WIdx].Output) {
                Consumed = true;
                break;
              }
          }
          // MedIR eliminates a compare whose flags are dead.  The machine
          // instruction still read the register after its last write, so it
          // must count for the body-only return-shape heuristic.  Read the
          // pre-DCE LowIR for distinct later instructions; flag micro-ops at
          // the producing instruction's own address are not consumers.
          if (!Consumed && LowBlk) {
            const va_t WriteAddr = Blk.Ops[WIdx].Addr;
            const va_t ReturnAddr = Blk.Ops[RetIdx].Addr;
            // AArch64's Q-register normalization may write 16 bytes for an
            // S/D field; only the recovered field's low bytes are relevant.
            const uint16_t FieldSize =
                ElemSz ? ElemSz
                       : std::min<uint16_t>(Blk.Ops[WIdx].Output.Size, 8);
            const uint64_t RegEnd = C.RegOff + FieldSize;
            for (const LowOp &O : LowBlk->Ops) {
              if (O.Addr <= WriteAddr || O.Addr >= ReturnAddr)
                continue;
              for (uint8_t K = 0; K < O.NumInputs; ++K) {
                const NdVar &In = O.Inputs[K];
                if (In.isReg() && In.Offset < RegEnd &&
                    C.RegOff < In.Offset + In.Size) {
                  Consumed = true;
                  break;
                }
              }
              if (Consumed)
                break;
            }
          }
          if (Consumed)
            continue;
          MedReturnReg RR;
          RR.RegOff = C.RegOff;
          RR.IsFP = C.IsFP;
          RR.Size = ElemSz ? (ElemSz >= 8 ? 8 : (ElemSz >= 4 ? 4 : ElemSz)) : 8;
          BlkFields.push_back(RR);
        }
        if (BlkFields.size() >= 2) {
          Fields = std::move(BlkFields);
          break;
        }
      }
      if (Fields.size() < 2)
        continue;
      bool AnyInt = false, AnyFP = false;
      for (const auto &F : Fields)
        (F.IsFP ? AnyFP : AnyInt) = true;
      if (AnyInt && AnyFP)
        continue; // AArch64 never mixes GP and FP fields in a register return
      MF.MultiReturn = std::move(Fields);
      Proved = true;
    }

    // A routine whose returns pass on what a call returned in a record, as
    // a Rust function returns the slice its allocator's call gave, proves
    // its own fields only once that call returns the record: a call's
    // implicit clobber is no field.  Each round after a proof remodels the
    // calls of the routines proven so far
    // (materializeKnownStructReturnCallSites) and tries again the shapes
    // their callers read that no proof took yet.
    //
    // Nothing need read the forwarded routine's record after its call
    // there, as `bl make; ldp x29, x30, [sp], #16; ret` does not, and
    // Rust's catch_unwind::cleanup keeps __rust_panic_cleanup's X1 in X20
    // across another call: the routine whose call clobber a field's value at
    // a return comes from, through copies, takes the forwarder's shape as a
    // candidate of its own, proven and remodeled before the forwarder is.
    const auto ProveCandidates = [&] {
      bool Any = false;
      for (auto &MF : Result.MedFuncs)
        if (MF.MultiReturn.empty())
          if (const auto Shape = CallerHFAShapes.find(MF.Entry);
              Shape != CallerHFAShapes.end() &&
              returnsStructFields(MF, Shape->second, Img.Arch, Img.abiFormat(),
                                  FirstWordObserved.count(MF.Entry) != 0)) {
            MF.MultiReturn = Shape->second;
            Any = true;
          }
      return Any;
    };
    const auto ForwardCandidates = [&] {
      std::set<va_t> Entries;
      for (const auto &MF : Result.MedFuncs)
        Entries.insert(MF.Entry);
      bool Added = false;
      for (const auto &MF : Result.MedFuncs) {
        if (!MF.MultiReturn.empty())
          continue;
        const auto Shape = CallerHFAShapes.find(MF.Entry);
        if (Shape == CallerHFAShapes.end())
          continue;
        for (const va_t Callee : forwardedRecordCallees(
                 MF, Shape->second,
                 limits::pipeline::kStructReturnForwarderScanOps)) {
          if (!Entries.count(Callee) || ConflictingCallerShapes.count(Callee))
            continue;
          const auto [It, Inserted] =
              CallerHFAShapes.emplace(Callee, Shape->second);
          if (!Inserted)
            continue;
          if (FirstWordObserved.count(MF.Entry))
            FirstWordObserved.insert(Callee);
          Added = true;
        }
      }
      return Added;
    };
    for (int Round = 0;
         Round < limits::pipeline::kStructReturnFromBodyRoundLimit; ++Round) {
      if (ForwardCandidates() && ProveCandidates())
        Proved = true;
      if (!Proved)
        break;
      Proved = false;
      if (llvm::none_of(Result.MedFuncs, [&](const MedFunc &MF) {
            return MF.MultiReturn.empty() && CallerHFAShapes.count(MF.Entry);
          }))
        break;
      materializeKnownStructReturnCallSites(Img, Result);
      Proved = ProveCandidates();
    }
  }
}

} // namespace neverd
