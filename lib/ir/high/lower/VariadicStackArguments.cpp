//===- VariadicStackArguments.cpp - Stack slots a call stores -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "VariadicStackArguments.h"

#include "CallArgCollectionDetail.h"
#include "HighEntryStackOffsets.h"

#include "neverd/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallBitVector.h"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace detail {

namespace {

const MedBlock *blockOf(const MedFunc &Func, int Id) {
  for (const auto &Block : Func.Blocks)
    if (Block.Id == Id)
      return &Block;
  return nullptr;
}

} // namespace

/// The lookups of one function (VariadicStackArguments.h).
class FunctionLookups {
public:
  explicit FunctionLookups(const MedFunc &Func) : Func(Func) {}

  const MedFunc &Func;
  std::vector<va_t> CallSiteStarts;
  std::unique_ptr<std::map<va_t, unsigned>> ProtectedPrefixes;

  /// The first block with \p Id, as blockOf finds it.
  const MedBlock *block(int Id) {
    if (!HasBlocks) {
      HasBlocks = true;
      FirstById.reserve(Func.Blocks.size());
      for (const MedBlock &Block : Func.Blocks)
        if (isKey(Block.Id))
          FirstById.try_emplace(Block.Id, &Block);
    }
    if (!isKey(Id))
      return blockOf(Func, Id);
    const auto Found = FirstById.find(Id);
    return Found == FirstById.end() ? nullptr : Found->second;
  }

  /// Every join of the function by its value.
  const std::map<std::pair<int, int>, const PhiNode *> &joins() {
    indexValues();
    return Joins;
  }

  /// The values whose version zero a first write sets.
  const std::set<std::pair<int, int>> &setValues() {
    indexValues();
    return SetValues;
  }

  /// Whether \p Block, or a block it reaches, reads \p View before writing
  /// it: the reads the sub-register fixup keeps a view in step with writes
  /// to the whole register for.
  bool viewReadFrom(const MedBlock &Block, const MedVar &View) {
    // Among blocks that share an id only the first is another's successor.
    if (block(Block.Id) != &Block)
      return readsViewFrom(Block, View);
    const auto Key = std::make_pair(View.RegOff, View.Size);
    auto Found = ViewReaders.find(Key);
    if (Found == ViewReaders.end())
      Found = ViewReaders.emplace(Key, blocksReachingRead(View)).first;
    return Found->second.count(&Block);
  }

private:
  static bool isKey(int Id) {
    return Id != llvm::DenseMapInfo<int>::getEmptyKey() &&
           Id != llvm::DenseMapInfo<int>::getTombstoneKey();
  }

  void indexValues() {
    if (HasValues)
      return;
    HasValues = true;
    for (const auto &Block : Func.Blocks) {
      for (const auto &P : Block.Phis)
        Joins.emplace(std::make_pair(P.Output.Id, P.Output.SSAVer), &P);
      // A version-zero write other than the entry's self-copy is a family's
      // first write, not its incoming value.
      for (const auto &Op : Block.Ops)
        if (Op.Output.Kind == MedVar::Reg && Op.Output.SSAVer == 0 &&
            !(Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
              Op.Inputs[0] == Op.Output))
          SetValues.emplace(Op.Output.Id, 0);
    }
  }

  /// Whether \p Block reads \p View before it writes that version.
  static bool readsViewFirst(const MedBlock &Block, const MedVar &View) {
    std::set<int> Written;
    for (const auto &Op : Block.Ops) {
      for (uint8_t I = 0; I < Op.NumInputs; ++I) {
        const MedVar &Input = Op.Inputs[I];
        if (Input.Kind == MedVar::Reg && Input.RegOff == View.RegOff &&
            Input.Size == View.Size && !Written.count(Input.SSAVer))
          return true;
      }
      if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == View.RegOff &&
          Op.Output.Size == View.Size)
        Written.insert(Op.Output.SSAVer);
    }
    return false;
  }

  /// viewReadFrom by a walk from \p Block.
  bool readsViewFrom(const MedBlock &Block, const MedVar &View) {
    std::set<int> Seen{Block.Id};
    std::vector<const MedBlock *> Pending{&Block};
    while (!Pending.empty()) {
      const MedBlock *Current = Pending.back();
      Pending.pop_back();
      if (readsViewFirst(*Current, View))
        return true;
      for (int Succ : Current->Succs)
        if (Seen.insert(Succ).second)
          if (const MedBlock *Next = block(Succ))
            Pending.push_back(Next);
    }
    return false;
  }

  /// The first blocks of their ids that viewReadFrom holds of: those that
  /// read \p View first, and every block with a way to one.
  llvm::DenseSet<const MedBlock *> blocksReachingRead(const MedVar &View) {
    llvm::DenseMap<const MedBlock *, std::vector<const MedBlock *>> Entering;
    llvm::DenseSet<const MedBlock *> Reaching;
    std::vector<const MedBlock *> Pending;
    for (const MedBlock &Block : Func.Blocks) {
      if (block(Block.Id) != &Block)
        continue;
      for (int Succ : Block.Succs)
        if (const MedBlock *Next = block(Succ))
          Entering[Next].push_back(&Block);
      if (readsViewFirst(Block, View) && Reaching.insert(&Block).second)
        Pending.push_back(&Block);
    }
    while (!Pending.empty()) {
      const MedBlock *Current = Pending.back();
      Pending.pop_back();
      const auto From = Entering.find(Current);
      if (From == Entering.end())
        continue;
      for (const MedBlock *Pred : From->second)
        if (Reaching.insert(Pred).second)
          Pending.push_back(Pred);
    }
    return Reaching;
  }

  llvm::DenseMap<int, const MedBlock *> FirstById;
  std::map<std::pair<int, int>, const PhiNode *> Joins;
  std::set<std::pair<int, int>> SetValues;
  std::map<std::pair<uint64_t, uint16_t>, llvm::DenseSet<const MedBlock *>>
      ViewReaders;
  bool HasBlocks = false;
  bool HasValues = false;
};

std::shared_ptr<FunctionLookups> functionLookups(const MedFunc &Func) {
  return std::make_shared<FunctionLookups>(Func);
}

bool startsCallSite(FunctionLookups &Lookups, va_t Address) {
  auto &Starts = Lookups.CallSiteStarts;
  if (Starts.empty()) {
    const auto &EH = Lookups.Func.ExceptionMetadata;
    if (!EH || !EH->Itanium || !EH->Itanium->IsCallSiteAddressForm)
      return false;
    const auto &Rows = EH->Itanium->CallSites;
    Starts.reserve(Rows.size());
    for (const auto &Site : Rows)
      Starts.push_back(Site.GuardedRange.Begin);
    // A cold part can contribute rows out of address order.
    if (!std::is_sorted(Starts.begin(), Starts.end()))
      std::sort(Starts.begin(), Starts.end());
  }
  return std::binary_search(Starts.begin(), Starts.end(), Address);
}

unsigned protectedArgumentPrefix(FunctionLookups &Lookups, va_t Target,
                                 llvm::ArrayRef<uint64_t> Registers) {
  // Only a selection without call bindings needs these sites. Index them
  // once, using the same setup window as takePredecessorRegisters.
  auto &Prefixes = Lookups.ProtectedPrefixes;
  if (!Prefixes) {
    Prefixes = std::make_unique<std::map<va_t, unsigned>>();
    llvm::SmallBitVector Written(Registers.size());
    for (const MedBlock &B : Lookups.Func.Blocks) {
      if (B.ExceptionalSuccs.empty() || B.Ops.empty() || B.Preds.size() != 1)
        continue;
      const MedOp &Call = B.Ops.front();
      if (!call_args_detail::unboundRegisterCall(Call) ||
          !startsCallSite(Lookups, B.StartAddr))
        continue;
      const MedBlock *Pred = Lookups.block(B.Preds.front());
      if (!Pred || Pred->Succs.size() != 1 || Pred->EndAddr != B.StartAddr)
        continue;
      Written.reset();
      call_args_detail::forEachSetupWrite(*Pred, [&](const MedOp &Op, int) {
        auto Slot =
            std::find(Registers.begin(), Registers.end(), Op.Output.RegOff);
        if (Slot != Registers.end())
          Written.set(Slot - Registers.begin());
      });
      unsigned Count = 0;
      while (Count < Registers.size() && Written.test(Count))
        ++Count;
      if (Count) {
        auto &Prefix = (*Prefixes)[Call.Inputs[0].ConstVal];
        Prefix = std::max(Prefix, Count);
      }
    }
  }
  auto It = Prefixes->find(Target);
  return It == Prefixes->end() ? 0 : It->second;
}

namespace {

/// Whether \p Phi joins, directly or through other joins, an unavailable
/// register value. A function taking only a narrower view as its parameter
/// never materializes the whole register's incoming value.
bool joinsIncomingValue(FunctionLookups &Lookups, const PhiNode &Phi) {
  const MedFunc &Func = Lookups.Func;
  const auto &Joins = Lookups.joins();
  const auto &SetValues = Lookups.setValues();
  std::set<const PhiNode *> Seen{&Phi};
  std::vector<const PhiNode *> Pending{&Phi};
  const auto Unavailable = [&](const MedVar &Arg) {
    if (Arg.Kind == MedVar::Unspecified)
      return true;
    if (Arg.Kind == MedVar::Reg && Arg.SSAVer == 0 &&
        !SetValues.count({Arg.Id, 0}) &&
        !std::any_of(
            Func.Params.begin(), Func.Params.end(), [&](const MedVar &Param) {
              return Param.RegOff == Arg.RegOff && Param.Size >= Arg.Size;
            }))
      return true;
    const auto It = Joins.find({Arg.Id, Arg.SSAVer});
    if (Arg.Kind == MedVar::Reg && It != Joins.end() &&
        Seen.insert(It->second).second)
      Pending.push_back(It->second);
    return false;
  };
  while (!Pending.empty()) {
    const PhiNode *Current = Pending.back();
    Pending.pop_back();
    if (Current->ExceptionalEntry && Unavailable(*Current->ExceptionalEntry))
      return true;
    if (Current->Args.empty() && !Current->ExceptionalEntry)
      return true;
    for (const auto &[Pred, Arg] : Current->Args) {
      if (!Lookups.block(Pred) || Unavailable(Arg))
        return true;
    }
  }
  return false;
}

/// registerPhi for a walk that keeps \p Lookups from block to block.
const PhiNode *registerPhiIn(FunctionLookups &Lookups, const MedBlock &Block,
                             uint64_t RegOff, const TargetRegInfo &TRI) {
  auto OnRegister = [&](const PhiNode &Phi) {
    return Phi.Output.Kind == MedVar::Reg && Phi.Output.RegOff == RegOff &&
           Phi.Output.Size > 0;
  };
  const PhiNode *Widest = nullptr;
  for (const auto &Phi : Block.Phis)
    if (OnRegister(Phi) && (!Widest || Phi.Output.Size > Widest->Output.Size))
      Widest = &Phi;
  // A zero-extending view's join holds only the low bytes of the whole
  // register's, which holds them too.  It stands for the register only
  // where the whole join takes the register's incoming value, which a
  // function taking only the view as its parameter never materializes.
  std::optional<bool> WidestJoinsIncoming;
  const auto WideUnmaterialized = [&] {
    if (!WidestJoinsIncoming)
      WidestJoinsIncoming = joinsIncomingValue(Lookups, *Widest);
    return *WidestJoinsIncoming;
  };
  const PhiNode *RequiredView = nullptr;
  for (const auto &Phi : Block.Phis)
    if (OnRegister(Phi) && Phi.Output.Size < Widest->Output.Size &&
        TRI.writeZeroExtends(RegOff, Phi.Output.Size) &&
        Lookups.viewReadFrom(Block, Phi.Output) && WideUnmaterialized() &&
        (!RequiredView || Phi.Output.Size > RequiredView->Output.Size))
      RequiredView = &Phi;
  for (const auto &Phi : Block.Phis)
    if (OnRegister(Phi) &&
        (Phi.Output.Size == Widest->Output.Size ||
         !TRI.writeZeroExtends(RegOff, Phi.Output.Size) ||
         (Lookups.viewReadFrom(Block, Phi.Output) && WideUnmaterialized())))
      return Phi.Output.Size == Widest->Output.Size && RequiredView
                 ? RequiredView
                 : &Phi;
  return Widest;
}

} // namespace

const PhiNode *registerPhi(const MedFunc &Func, const MedBlock &Block,
                           uint64_t RegOff, const TargetRegInfo &TRI) {
  FunctionLookups Lookups(Func);
  return registerPhiIn(Lookups, Block, RegOff, TRI);
}

namespace {

/// The register the op at \p Index of \p Block writes, as a value: the
/// whole write a synthetic low-register sync mirrors stands for the sync
/// (wholeArgRegWriteInBlock), since the register still holds all of it.
MedVar registerWrittenAt(const MedBlock &Block, size_t Index,
                         const TargetRegInfo &TRI, BinaryFormat Format) {
  const int Whole = wholeArgRegWriteInBlock(Block, static_cast<int>(Index), TRI,
                                            TRI.integerArgumentLayout(Format));
  return Block.Ops[Whole >= 0 ? static_cast<size_t>(Whole) : Index].Output;
}

/// The register at \p RegOff as it enters \p Block, which
/// reachingRegisterAtBlockEntry describes.  Under the convention \p *Calls,
/// a call that may change the \p Size-byte view ends a path as a write does,
/// and so does an entry of the exception runtime; the first value such an end
/// leaves is kept in \p Left.  \p ReachedEntry says whether a path reached
/// the function's entry, where the register holds its incoming value.
bool registerEntering(const MedFunc &Func, const MedBlock &Block,
                      uint64_t RegOff, const TargetRegInfo &TRI,
                      const BinaryFormat *Calls, uint16_t Size, MedVar &Out,
                      std::optional<MedVar> &Left, bool &ReachedEntry,
                      bool ParameterAtEntry = false,
                      FunctionLookups *Shared = nullptr) {
  FunctionLookups Own(Func);
  FunctionLookups &Lookups = Shared && &Shared->Func == &Func ? *Shared : Own;
  auto blockById = [&](int Id) { return Lookups.block(Id); };

  std::set<int> Visited;
  std::function<bool(const MedBlock &, MedVar &)> entryOf;
  std::function<bool(const MedBlock &, MedVar &)> exitOf;
  // The stack pointer as the unwinder enters landing pad \p Pad.  MedSSA
  // carries the frame's registers over each exceptional edge from the end of
  // the block it protects, as over an ordinary edge, and joins them in a phi
  // where they differ.  With no phi every edge brings one value, so the first
  // that resolves names it; two that resolve must agree.
  const auto stackPointerEnteringLandingPad = [&](const MedBlock &Pad,
                                                  MedVar &R) {
    std::optional<MedVar> Common;
    for (const ExceptionalEdge &Edge : Pad.ExceptionalPreds) {
      const MedBlock *Source = blockById(Edge.BlockId);
      MedVar Value;
      if (!Source || !exitOf(*Source, Value))
        continue;
      if (Common && (Common->Kind != Value.Kind || Common->Id != Value.Id ||
                     Common->SSAVer != Value.SSAVer))
        return false;
      Common = Value;
    }
    if (!Common)
      return false;
    R = *Common;
    return true;
  };
  entryOf = [&](const MedBlock &Blk, MedVar &R) -> bool {
    if (!Visited.insert(Blk.Id).second)
      return false;
    if (const PhiNode *Phi = registerPhiIn(Lookups, Blk, RegOff, TRI)) {
      R = Phi->Output;
      return true;
    }
    if (Calls && Blk.isRuntimeEntry() && !Left)
      Left = MedVar::makeUnspecified(Size, TRI.TheArch);
    // A landing pad has no ordinary predecessor: the unwinder enters it with
    // the stack pointer of the call it protects.
    if (Blk.Preds.empty() && RegOff == TRI.StackPointer &&
        !Blk.ExceptionalPreds.empty())
      return stackPointerEnteringLandingPad(Blk, R);
    if (Blk.Preds.empty()) {
      ReachedEntry |= !Blk.isRuntimeEntry();
      // Function entry: the identity COPY is the live-in. Do not invent every
      // unused incoming parameter; a later 1-arg call still has rdx live.
      for (const auto &Op : Blk.Ops) {
        if (Op.Opcode != NdOp::COPY)
          break;
        if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == RegOff &&
            Op.Output.Size > 0 && Op.NumInputs >= 1 &&
            Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].RegOff == RegOff &&
            Op.Inputs[0].Id == Op.Output.Id && Op.Inputs[0].SSAVer == 0) {
          R = Op.Output;
          return true;
        }
      }
      // A parameter the body only passes on has no such COPY, nothing in it
      // reading the register: it enters as the parameter it is.
      if (ParameterAtEntry && !Blk.isRuntimeEntry())
        for (size_t I = 0; I < Func.Params.size(); ++I)
          if (Func.Params[I].RegOff == RegOff) {
            R = Func.Params[I];
            R.Kind = MedVar::Param;
            R.Id = static_cast<int>(I);
            return true;
          }
      return false;
    }
    for (int P : Blk.Preds)
      if (const MedBlock *PB = blockById(P))
        if (exitOf(*PB, R))
          return true;
    return false;
  };
  exitOf = [&](const MedBlock &Blk, MedVar &R) -> bool {
    for (auto It = Blk.Ops.rbegin(); It != Blk.Ops.rend(); ++It) {
      if (It->Output.Kind == MedVar::Reg && It->Output.RegOff == RegOff &&
          It->Output.Size > 0) {
        R = registerWrittenAt(Blk, static_cast<size_t>(Blk.Ops.rend() - It - 1),
                              TRI, Calls ? *Calls : BinaryFormat::Unknown);
        return true;
      }
      if (!Calls)
        continue;
      for (const MedVar &Aux : It->IntrinsicOutputs)
        if (Aux.Kind == MedVar::Reg && Aux.RegOff == RegOff && Aux.Size > 0) {
          R = Aux;
          return true;
        }
      if (auto Value = valueLeftByCall(Func, *It, RegOff, Size, TRI, *Calls)) {
        if (!Left)
          Left = *Value;
        return false;
      }
    }
    return entryOf(Blk, R);
  };

  return entryOf(Block, Out);
}

} // namespace

bool reachingRegisterAtBlockEntry(const MedFunc &Func, const MedBlock &Block,
                                  uint64_t RegOff, const TargetRegInfo &TRI,
                                  MedVar &Out, bool ParameterAtEntry,
                                  FunctionLookups *Lookups) {
  std::optional<MedVar> Left;
  bool ReachedEntry = false;
  return registerEntering(Func, Block, RegOff, TRI, /*Calls=*/nullptr,
                          /*Size=*/0, Out, Left, ReachedEntry, ParameterAtEntry,
                          Lookups);
}

bool reachingRegisterAtCall(const MedFunc &Func, const MedBlock &Block,
                            size_t CallIdx, uint64_t RegOff,
                            const TargetRegInfo &TRI, BinaryFormat Format,
                            MedVar &Out, bool ParameterAtEntry,
                            FunctionLookups *Lookups) {
  const auto Size = static_cast<uint16_t>(TRI.PointerSize);
  for (size_t J = std::min(CallIdx, Block.Ops.size()); J-- > 0;) {
    const MedOp &Op = Block.Ops[J];
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == RegOff &&
        Op.Output.Size > 0) {
      Out = registerWrittenAt(Block, J, TRI, Format);
      return true;
    }
    for (const MedVar &Aux : Op.IntrinsicOutputs)
      if (Aux.Kind == MedVar::Reg && Aux.RegOff == RegOff && Aux.Size > 0) {
        Out = Aux;
        return true;
      }
    if (auto Value = valueLeftByCall(Func, Op, RegOff, Size, TRI, Format)) {
      Out = *Value;
      return true;
    }
  }
  // What the calls left is the value only where they end every path: one
  // that reaches the function's entry brings the incoming value.
  std::optional<MedVar> Left;
  bool ReachedEntry = false;
  if (registerEntering(Func, Block, RegOff, TRI, &Format, Size, Out, Left,
                       ReachedEntry, ParameterAtEntry, Lookups))
    return true;
  if (!Left || ReachedEntry)
    return false;
  Out = *Left;
  return true;
}

std::vector<StackSlotValue>
storedStackArguments(const MedFunc &Func, const MedBlock &Block, size_t CallIdx,
                     Arch TheArch, BinaryFormat Format,
                     HighEntryStackOffsets &Offsets) {
  const auto &TRI = getTargetRegInfo(TheArch);
  const int64_t Slot = TRI.PointerSize;
  std::vector<StackSlotValue> Arguments;
  if (Slot <= 0 || CallIdx >= Block.Ops.size())
    return Arguments;
  // The stack pointer the call is made with: the last one its block defines,
  // or else the one reaching the block.
  MedVar CallStack;
  bool Known = false;
  for (size_t J = CallIdx; J-- > 0 && !Known;)
    if (const MedVar &Out = Block.Ops[J].Output;
        Out.Kind == MedVar::Reg && Out.RegOff == TRI.StackPointer && Out.Size) {
      CallStack = Out;
      Known = true;
    }
  if (!Known)
    Known = reachingRegisterAtBlockEntry(Func, Block, TRI.StackPointer, TRI,
                                         CallStack);
  const std::optional<int64_t> Base =
      Known ? Offsets.offset(CallStack) : std::nullopt;
  if (!Base)
    return Arguments;
  std::map<int64_t, StackSlotValue> Slots;
  for (size_t J = CallIdx; J-- > 0;) {
    const MedOp &Op = Block.Ops[J];
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      break;
    if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2)
      continue;
    const std::optional<int64_t> At = Offsets.offset(Op.Inputs[0]);
    if (!At || *At < *Base || (*At - *Base) % Slot != 0)
      continue;
    const int64_t Bytes = std::max<int64_t>(Op.Inputs[1].Size, Slot);
    for (int64_t Byte = 0; Byte < Bytes; Byte += Slot)
      Slots.try_emplace(
          *At - *Base + Byte,
          StackSlotValue{Op.Inputs[1], static_cast<uint16_t>(Byte)});
  }
  for (int64_t Offset = 0; Slots.count(Offset); Offset += Slot)
    Arguments.push_back(Slots.at(Offset));
  // A slot that holds only a scratch register's undefined incoming value, as
  // an alignment `push rax` fills one, is no argument: above the arguments it
  // is left out, and below one it keeps its place, as zero.
  const auto Undefined = [&](const StackSlotValue &Argument) {
    return holdsUndefinedIncomingScratch(Func, TheArch, Format, Argument.Value);
  };
  while (!Arguments.empty() && Undefined(Arguments.back()))
    Arguments.pop_back();
  for (StackSlotValue &Argument : Arguments)
    if (Undefined(Argument))
      Argument = {MedVar::makeConst(0, static_cast<uint16_t>(Slot)), 0};
  return Arguments;
}

} // namespace detail

void sizeVariadicOverflowFromStores(std::vector<MedFunc> &Funcs, Arch TheArch,
                                    BinaryFormat Format) {
  const auto &TRI = getTargetRegInfo(TheArch);
  std::map<va_t, MedFunc *> Callees;
  for (MedFunc &F : Funcs)
    if (F.takesVectorArgumentRegisters() && F.VariadicOverflowCount == 0)
      Callees[F.Entry] = &F;
  if (Callees.empty() || TRI.PointerSize <= 0)
    return;
  // What each caller's calls store, read from the caller alone on the
  // workers; the widest per callee is the same in any order of merging.
  std::vector<std::map<va_t, int>> StoredByCaller(Funcs.size());
  std::vector<uint64_t> Weights;
  Weights.reserve(Funcs.size());
  for (const MedFunc &Caller : Funcs) {
    uint64_t Weight = 1;
    for (const MedBlock &Block : Caller.Blocks)
      Weight += Block.Ops.size();
    Weights.push_back(Weight);
  }
  parallelForEachWeighted(Weights, [&](auto Claim, size_t Total) {
    for (size_t C; (C = Claim()) < Total;) {
      const MedFunc &Caller = Funcs[C];
      std::optional<detail::HighEntryStackOffsets> Offsets;
      for (const MedBlock &Block : Caller.Blocks)
        for (size_t I = 0; I < Block.Ops.size(); ++I) {
          const MedOp &Call = Block.Ops[I];
          if (Call.Opcode != NdOp::CALL || !Call.NumInputs ||
              !Call.Inputs[0].isConst() ||
              !Callees.count(Call.Inputs[0].ConstVal))
            continue;
          if (!Offsets)
            Offsets.emplace(Caller, TheArch);
          const int Stored =
              static_cast<int>(detail::storedStackArguments(
                                   Caller, Block, I, TheArch, Format, *Offsets)
                                   .size());
          int &Count = StoredByCaller[C][Call.Inputs[0].ConstVal];
          Count = std::max(Count, Stored);
        }
    }
  });
  std::map<va_t, int> Widest;
  for (const std::map<va_t, int> &Stored : StoredByCaller)
    for (const auto &[Entry, Count] : Stored) {
      int &Most = Widest[Entry];
      Most = std::max(Most, Count);
    }
  // One trailing stack parameter per overflow argument, as
  // finalizeVariadicCallees adds them: the va_arg walk reads memory, so only
  // their position after the register parameters and their width matter.
  for (const auto &[Entry, Stored] : Widest) {
    const int Count = std::min(Stored, limits::kMaxCallArgs);
    if (Count <= 0)
      continue;
    MedFunc &Callee = *Callees.at(Entry);
    int MaxId = 0;
    for (const MedVar &P : Callee.Params)
      MaxId = std::max(MaxId, P.Id);
    for (int K = 0; K < Count; ++K) {
      MedVar P;
      P.Kind = MedVar::Param;
      P.Id = ++MaxId;
      P.RegOff = kNoParamReg;
      P.Size = static_cast<uint16_t>(TRI.PointerSize);
      P.TheArch = TheArch;
      Callee.Params.push_back(P);
    }
    Callee.VariadicOverflowCount = Count;
  }
}

} // namespace neverd
