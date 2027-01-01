//===- MedLiveValues.cpp - The values an effect comes from ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Nothing is live until an effect needs it.  What becomes live can make a
/// store or a branch matter, whose inputs are live then.
///
//===----------------------------------------------------------------------===//

#include "MedLiveValues.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedDCE.h"
#include "neverd/ir/med/MedPrologueSaves.h"

#include "llvm/ADT/Hashing.h"
#include "llvm/ADT/STLExtras.h"

#include <map>
#include <tuple>
#include <unordered_map>

namespace neverd {

namespace {
/// No block of the function.
constexpr size_t kOutside = ~size_t{0};

/// Whether \p Op gives one value whatever its inputs hold.
bool ignoresInputs(const MedOp &Op) {
  if (Op.NumInputs != 2)
    return false;
  const auto IsZero = [](const MedVar &V) {
    return V.isConst() && !V.ConstVal;
  };
  switch (Op.Opcode) {
  case NdOp::INT_MULT:
  case NdOp::INT_AND:
    return IsZero(Op.Inputs[0]) || IsZero(Op.Inputs[1]);
  case NdOp::INT_SUB:
  case NdOp::INT_XOR:
    return !Op.Inputs[0].isConst() && Op.Inputs[0] == Op.Inputs[1] &&
           Op.Inputs[0].Size == Op.Inputs[1].Size;
  default:
    return false;
  }
}
} // namespace

void LiveValues::Landings::add(const Landings &Other) {
  if (Other.none())
    return;
  if (none())
    *this = Other;
  else if (!(*this == Other))
    *this = {std::nullopt, true};
}

LiveValues::LiveValues(MedFunc &Func, Arch TheArch, BinaryFormat Format,
                       const FrameByteRuns *CallbackReads)
    : Func(Func), TRI(getTargetRegInfo(TheArch)), Blocks(Func.Blocks.size()) {
  for (size_t B = 0; B < Blocks.size(); ++B) {
    Blocks[B].Body = &Func.Blocks[B];
    Positions.try_emplace(Func.Blocks[B].Id, B);
  }
  visitReturnedRegisters(Func, TRI, [&](const MedVar &V) {
    read(V);
    if (V.Id >= 0)
      Returned.insert({V.Id, V.SSAVer});
  });
  // The stores into the own frame that nothing but known loads can read back.
  std::map<const MedOp *, std::vector<const MedOp *>> Readers;
  if (CallbackReads)
    Readers = frameStoreReaders(Func, TheArch, Format, *CallbackReads);
  for (size_t B = 0; B < Blocks.size(); ++B) {
    Block &At = Blocks[B];
    for (const int Id : At.Body->Succs)
      if (const auto To = Positions.find(Id);
          To != Positions.end() && !llvm::is_contained(At.After, To->second)) {
        At.After.push_back(To->second);
        Blocks[To->second].Before.push_back(B);
      }
    At.Choice = choiceOf(*At.Body);
    for (const PhiNode &Phi : At.Body->Phis)
      if (Phi.Output.Id >= 0)
        Joins.try_emplace({Phi.Output.Id, Phi.Output.SSAVer}, &Phi, B);
    for (const MedOp &Op : At.Body->Ops) {
      if (Op.Output.Id >= 0)
        Definitions[{Op.Output.Id, Op.Output.SSAVer}].push_back(&Op);
      if (&Op == At.Choice ||
          (Op.Opcode == NdOp::BRANCH && !At.Body->Succs.empty()))
        continue;
      if (const auto Own = Readers.find(&Op); Own != Readers.end()) {
        for (const MedOp *Load : Own->second)
          ReadBack[Load].emplace_back(&Op, B);
        continue;
      }
      if (readsInputsForEffect(Func, TRI, Op))
        readInputs(Op);
      At.Acts |= isDeed(Op) || Op.Opcode == NdOp::RETURN;
    }
  }
  for (const MedCallInfo &Call : Func.CallInfos) {
    for (const MedVar &Argument : Call.Args)
      read(Argument);
    if (const auto At = Positions.find(Call.BlockId);
        At != Positions.end() && Call.OpIdx >= 0 &&
        static_cast<size_t>(Call.OpIdx) < Blocks[At->second].Body->Ops.size())
      Calls.try_emplace(&Blocks[At->second].Body->Ops[Call.OpIdx], &Call);
  }
  findTwins();
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (Clobber.PreservedPrefixSize > 0)
      read(Clobber.PreservedInput);
  settle();
}

const MedOp *LiveValues::choiceOf(const MedBlock &Body) const {
  if (Body.Ops.empty() || Body.Succs.empty())
    return nullptr;
  const MedOp &Last = Body.Ops.back();
  if (Last.Opcode == NdOp::INDIR_BR)
    return llvm::any_of(Func.JumpTables,
                        [&](const JumpTable &Table) {
                          return Table.InsnAddr == Last.Addr &&
                                 !Table.AnalysisOnly;
                        })
               ? &Last
               : nullptr;
  if (Last.Opcode != NdOp::COND_BR || Last.NumInputs < 2)
    return nullptr;
  // A conditional tail call leaves the function one way.
  if (Body.Succs.size() >= 2)
    return &Last;
  const auto Only = Positions.find(Body.Succs.front());
  return Only != Positions.end() && Last.Inputs[0].isConst() &&
                 Last.Inputs[0].ConstVal == Blocks[Only->second].Body->StartAddr
             ? &Last
             : nullptr;
}

void LiveValues::read(const MedVar &V) {
  if (V.Id >= 0 && Live.insert({V.Id, V.SSAVer}).second)
    Worklist.push_back({V.Id, V.SSAVer});
}

void LiveValues::readInputs(const MedOp &Op) {
  for (uint8_t I = 0; I < Op.NumInputs; ++I)
    read(Op.Inputs[I]);
}

void LiveValues::act(size_t At) {
  Stale |= !Blocks[At].Acts;
  Blocks[At].Acts = true;
}

void LiveValues::keep(const MedBlock &Body, const MedOp &Op) {
  readInputs(Op);
  act(Positions.at(Body.Id));
  settle();
}

MedVar LiveValues::sourceOf(MedVar V) const {
  for (int Depth = 0; Depth < limits::kMaxStackPtrTraceDepth; ++Depth) {
    if (V.isConst() || V.Id < 0)
      break;
    if (const auto First = Alike.find({V.Id, V.SSAVer}); First != Alike.end())
      V = First->second;
    const auto Found = Definitions.find({V.Id, V.SSAVer});
    if (Found == Definitions.end() || Found->second.size() != 1 ||
        Found->second.front()->Opcode != NdOp::COPY ||
        Found->second.front()->NumInputs != 1)
      break;
    V = Found->second.front()->Inputs[0];
  }
  return V;
}

bool LiveValues::isDeed(const MedOp &Op) const {
  return readsInputsForEffect(Func, TRI, Op) ||
         (Op.Output.Id >= 0 &&
          Returned.contains({Op.Output.Id, Op.Output.SSAVer}));
}

llvm::SmallVector<const MedOp *> LiveValues::deeds(const MedBlock &Body) const {
  llvm::SmallVector<const MedOp *> Result;
  for (const MedOp &Op : Body.Ops)
    if (Op.Opcode != NdOp::BRANCH && isDeed(Op))
      Result.push_back(&Op);
  return Result;
}

/// Compares what two blocks do, one deed after another, and the values they
/// do it with.
class LiveValues::Comparison {
public:
  Comparison(const LiveValues &Values, const MedBlock &One,
             const MedBlock &Other)
      : Values(Values), One(One), Other(Other), Ones(Values.deeds(One)),
        Others(Values.deeds(Other)) {}

  bool doTheSame() {
    if (Ones.size() != Others.size())
      return false;
    for (size_t I = 0; I < Ones.size(); ++I) {
      const MedOp &Op = *Ones[I], &Twin = *Others[I];
      if (!alike(Op, Twin) || !passTheSame(Op, Twin))
        return false;
      if (Twin.Output.Id >= 0)
        Matches[{Twin.Output.Id, Twin.Output.SSAVer}] = Op.Output;
    }
    return true;
  }

  /// Whether \p V of One is what \p W of Other is.
  bool same(MedVar V, MedVar W, unsigned Depth = 0) {
    V = Values.sourceOf(V);
    W = Values.sourceOf(W);
    if (V.Size != W.Size || V.isConst() != W.isConst() ||
        Depth > limits::kMaxStackPtrTraceDepth)
      return false;
    if (V.isConst())
      return V.ConstVal == W.ConstVal;
    if (V.Id < 0 || W.Id < 0)
      return V == W;
    const ValueId Name{W.Id, W.SSAVer};
    if (const auto Match = Matches.find(Name); Match != Matches.end())
      W = Match->second;
    if (V.Id == W.Id && V.SSAVer == W.SSAVer)
      return true;
    const MedOp *Op = definition(One, V), *Twin = definition(Other, W);
    if (!Op || !Twin ||
        (Op->Opcode == NdOp::LOAD &&
         deedsBefore(One, Ones, *Op) != deedsBefore(Other, Others, *Twin)) ||
        !alike(*Op, *Twin, Depth + 1))
      return false;
    Matches[Name] = V;
    return true;
  }

private:
  bool alike(const MedOp &Op, const MedOp &Twin, unsigned Depth = 0) {
    if (Op.Opcode != Twin.Opcode || Op.NumInputs != Twin.NumInputs ||
        Op.Output.Size != Twin.Output.Size ||
        Op.MemoryOrdering != Twin.MemoryOrdering ||
        Op.MemoryAddressSpace != Twin.MemoryAddressSpace)
      return false;
    for (uint8_t I = 0; I < Op.NumInputs; ++I)
      if (!same(Op.Inputs[I], Twin.Inputs[I], Depth))
        return false;
    return true;
  }

  /// What a call passes stands beside the operation.
  bool passTheSame(const MedOp &Op, const MedOp &Twin) {
    const MedCallInfo *Call = Values.Calls.lookup(&Op),
                      *Again = Values.Calls.lookup(&Twin);
    return Call && Again
               ? Call->TargetName == Again->TargetName &&
                     llvm::equal(Call->Args, Again->Args,
                                 [&](const MedVar &V, const MedVar &W) {
                                   return same(V, W);
                                 })
               : Call == Again;
  }

  /// The operation of \p Body that computes \p V.
  const MedOp *definition(const MedBlock &Body, const MedVar &V) const {
    const auto Found = Values.Definitions.find({V.Id, V.SSAVer});
    if (Found == Values.Definitions.end() || Found->second.size() != 1)
      return nullptr;
    const MedOp *Op = Found->second.front();
    return Op >= Body.Ops.data() && Op < Body.Ops.data() + Body.Ops.size()
               ? Op
               : nullptr;
  }

  static size_t deedsBefore(const MedBlock &Body,
                            llvm::ArrayRef<const MedOp *> Deeds,
                            const MedOp &Op) {
    return llvm::partition_point(
               Deeds, [&](const MedOp *Deed) { return Deed < &Op; }) -
           Deeds.begin();
  }

  const LiveValues &Values;
  const MedBlock &One, &Other;
  const llvm::SmallVector<const MedOp *> Ones, Others;
  /// The value of One in the place of one of Other.
  llvm::SmallDenseMap<ValueId, MedVar, 8, ValueIdInfo> Matches;
};

bool LiveValues::findSame(size_t A, size_t B) {
  const Block &First = Blocks[A], &Second = Blocks[B];
  if (First.After != Second.After || !First.Body->ExceptionalSuccs.empty() ||
      !Second.Body->ExceptionalSuccs.empty())
    return false;
  Comparison Compared(*this, *First.Body, *Second.Body);
  if (!Compared.doTheSame())
    return false;
  if (!First.After.empty())
    for (const PhiNode &Phi : Blocks[First.After.front()].Body->Phis) {
      const auto Brings = [&](const Block &From) {
        return llvm::find_if(Phi.Args, [&](const auto &Argument) {
          return Argument.first == From.Body->Id;
        });
      };
      const auto V = Brings(First), W = Brings(Second);
      if (V != Phi.Args.end() && W != Phi.Args.end() &&
          Compared.same(V->second, W->second)) {
        const MedVar Source = sourceOf(W->second);
        if (Source.Id >= 0 && !Source.isConst())
          Alike.try_emplace({Source.Id, Source.SSAVer}, sourceOf(V->second));
      }
    }
  return true;
}

void LiveValues::findTwins() {
  // Blocks that do as many things of the same kinds on the way to one place.
  std::unordered_map<size_t, llvm::SmallVector<size_t, 1>> Kinds;
  for (size_t B = 0; B < Blocks.size(); ++B) {
    Block &At = Blocks[B];
    At.Twin = B;
    if (At.After.size() > 1)
      continue;
    size_t Kind = At.After.empty() ? kOutside : At.After.front();
    for (const MedOp *Op : deeds(*At.Body)) {
      Kind = llvm::hash_combine(Kind, Op->Opcode, Op->Output.Size);
      for (uint8_t I = 0; I < Op->NumInputs; ++I)
        if (const MedVar Source = sourceOf(Op->Inputs[I]); Source.isConst())
          Kind = llvm::hash_combine(Kind, I, Source.ConstVal);
    }
    auto &Others = Kinds[Kind];
    const auto First =
        llvm::find_if(Others, [&](size_t Other) { return findSame(Other, B); });
    if (First != Others.end())
      At.Twin = *First;
    else
      Others.push_back(B);
  }
}

void LiveValues::compareJoins(Block &At) const {
  At.Same.clear();
  if (At.LiveJoins.empty())
    return;
  using Value = std::tuple<bool, uint64_t, int>;
  std::map<std::vector<Value>, size_t> First;
  for (const size_t From : At.Before) {
    std::vector<Value> Values;
    for (const PhiNode *Phi : At.LiveJoins)
      for (const auto &[Id, Argument] : Phi->Args)
        if (Id == Blocks[From].Body->Id) {
          const MedVar Source = sourceOf(Argument);
          Values.push_back(Source.isConst()
                               ? Value{true, Source.ConstVal, Source.Size}
                               : Value{false, static_cast<uint64_t>(Source.Id),
                                       Source.SSAVer});
        }
    At.Same.push_back(First.try_emplace(std::move(Values), From).first->second);
  }
  if (First.size() < 2)
    At.Same.clear();
}

LiveValues::Landings LiveValues::along(size_t From, size_t To) const {
  const Block &At = Blocks[To];
  if (At.Same.empty())
    return At.Next;
  const size_t Way = llvm::find(At.Before, From) - At.Before.begin();
  return {Landing{To, At.Same[Way]}, false};
}

LiveValues::Landings LiveValues::ownLanding(size_t B) const {
  const Block &At = Blocks[B];
  // Twins go on to one block, and may bring it different values.
  if (At.After.size() == 1 && !Blocks[At.After.front()].Same.empty())
    return {Landing{At.Twin, along(B, At.After.front()).Only->From}, false};
  return {Landing{At.Twin, kOutside}, false};
}

void LiveValues::findLandings() {
  for (Block &At : Blocks) {
    At.Next = {};
    compareJoins(At);
  }
  // What a block comes to only grows, from nothing to one landing to several.
  std::vector<size_t> Work(Blocks.size());
  for (size_t B = 0; B < Blocks.size(); ++B)
    Work[B] = B;
  while (!Work.empty()) {
    const size_t B = Work.back();
    Work.pop_back();
    Block &At = Blocks[B];
    Landings Next;
    if (At.Acts || At.Chooses)
      Next = ownLanding(B);
    else
      for (const size_t To : At.After)
        Next.add(along(B, To));
    if (Next == At.Next)
      continue;
    At.Next = Next;
    Work.insert(Work.end(), At.Before.begin(), At.Before.end());
  }
}

bool LiveValues::choosesNow(size_t B) const {
  // Ways that come to several landings may come to the same ones, through a
  // branch behind them; that branch counts first. A way that comes to nothing
  // stays in a loop without an effect, which a compiler takes for finite, or
  // ends where the lift does.
  Landings Single;
  bool Several = false;
  for (const size_t To : Blocks[B].After) {
    const Landings Way = along(B, To);
    Several |= Way.Several;
    if (Way.Only)
      Single.add(Way);
  }
  return Single.Several || (Single.Only && Several);
}

void LiveValues::settle() {
  while (true) {
    while (!Worklist.empty()) {
      const ValueId Id = Worklist.back();
      Worklist.pop_back();
      if (const auto Join = Joins.find(Id); Join != Joins.end()) {
        const auto &[Phi, At] = Join->second;
        for (const auto &Incoming : Phi->Args)
          read(Incoming.second);
        if (Phi->ExceptionalEntry)
          read(*Phi->ExceptionalEntry);
        Blocks[At].LiveJoins.push_back(Phi);
        Stale = true;
      }
      if (const auto Found = Definitions.find(Id); Found != Definitions.end())
        for (const MedOp *Op : Found->second) {
          if (!ignoresInputs(*Op))
            readInputs(*Op);
          if (const auto Stores = ReadBack.find(Op); Stores != ReadBack.end())
            for (const auto &[Store, At] : Stores->second)
              if (LiveStores.insert(Store).second) {
                readInputs(*Store);
                act(At);
              }
        }
    }
    if (!Stale || Rounds == limits::ir::kMaxLiveValueRounds)
      return;
    Stale = false;
    ++Rounds;
    findLandings();
    for (size_t B = 0; B < Blocks.size(); ++B) {
      Block &At = Blocks[B];
      if (!At.Choice || At.Chooses || !choosesNow(B))
        continue;
      At.Chooses = Stale = true;
      readInputs(*At.Choice);
    }
  }
}

} // namespace neverd
