//===- PushedCallWords.cpp - Words pushed before a nested call ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PushedCallWords.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/SourceFrameAnalysis.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/WindowsPrintf.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RuntimeProviders.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"

#include <algorithm>

using namespace neverd;

PushedCallWords::PushedCallWords(
    const MedFunc &Func, const TargetRegInfo &TRI,
    const MedBlockIdIndex &Blocks, MedStackDeltaCache &Deltas,
    llvm::function_ref<const OwnFramePlaces &()> Own, ByCallee Routine,
    const BinaryImage *Win32Image)
    : Func(Func), TRI(TRI), Blocks(Blocks), Deltas(Deltas), Own(Own),
      Routine(Routine), Win32Image(Win32Image),
      Word(static_cast<int64_t>(TRI.PointerSize)) {}

std::optional<int64_t> PushedCallWords::frameTarget(const MedBlock &Block,
                                                    size_t Index,
                                                    int64_t CallStack) const {
  if (!Win32Image || !Index || Index >= Block.Ops.size())
    return std::nullopt;
  const auto &Call = Block.Ops[Index];
  if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
      Call.Inputs[0].Size != Word)
    return std::nullopt;
  const MedOp *Load = &Block.Ops[Index - 1];
  const bool Reload = Load->Addr != Call.Addr;
  if (Reload) {
    if (Func.SkippedSSA || !Func.CompleteLiftCoverage ||
        Call.Inputs[0].isConst())
      return std::nullopt;
    const auto Site = Deltas.definitions().find(Call.Inputs[0]);
    if (Site.Ambiguous || Site.Phi || !Site.Op || Site.Block != &Block ||
        Site.Op->Addr >= Call.Addr)
      return std::nullopt;
    Load = Site.Op;
  }
  if (Load->Dead || Load->Opcode != NdOp::LOAD || Load->NumInputs != 1 ||
      Load->Output != Call.Inputs[0] || Load->Output.Size != Word ||
      Load->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load->MemoryOrdering != NdMemoryOrdering::None)
    return std::nullopt;
  const auto Slot = Deltas.query(Load->Inputs[0]);
  if (!Slot || *Slot <= CallStack || *Slot > -Word)
    return std::nullopt;
  if (!Reload)
    return Slot;

  // A call through a register can reload its target before the last
  // outgoing stores. Require a local addressed from the earlier stack
  // pointer and follow the exact SSA value used as the target.
  if ((*Slot - CallStack) % Word ||
      !addressedBelowItsStackPointer(Func, TRI, Load->Inputs[0],
                                     &Deltas.definitions()))
    return std::nullopt;
  bool Stored = false;
  const auto Window = std::min(Index, limits::kMaxCallSetupStackProofWork);
  for (size_t I = Index; I > Index - Window;) {
    const MedOp &Op = Block.Ops[--I];
    if (&Op == Load)
      return Stored ? Slot : std::nullopt;
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return std::nullopt;
    if (Op.Output.Kind == MedVar::Temp &&
        (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_ZEXT ||
         Op.Opcode == NdOp::COPY))
      continue;
    if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 ||
        Op.Inputs[1].Size != Word)
      return std::nullopt;
    const auto At = Deltas.query(Op.Inputs[0]);
    if (!At || *At < CallStack || *At >= *Slot || (*At - CallStack) % Word)
      return std::nullopt;
    Stored = true;
  }
  return std::nullopt;
}

const libc::LibCVariadicForward *
PushedCallWords::printfRoutine(const MedCallInfo &Call) const {
  if (!Win32Image || Func.SkippedSSA || !Func.CompleteLiftCoverage ||
      Win32Image->IsRelocatable || Win32Image->getPointerSize() != Word ||
      Call.ArgumentsFromPrototype || !Call.Args.empty())
    return nullptr;
  const auto *Import = Win32Image->findImportAt(Call.TargetAddr);
  if (!Import || Import->IsDelayImport || Import->Name != Call.TargetName ||
      !(coff_loader::isX86LegacyCRTProvider(Import->Module) ||
        coff_loader::isUCRTStdioProvider(Import->Module)))
    return nullptr;
  return libc::windowsPrintfRoutine(Import->Name);
}

std::optional<size_t> PushedCallWords::printfSpills(
    const AbiCallContext &C, const libc::LibCVariadicForward &Print,
    llvm::ArrayRef<MedVar> Args, llvm::ArrayRef<int64_t> Offsets,
    BytesFromStore Reaching) const {
  if (!Win32Image || !Print.FixedCount || Print.FixedCount >= Args.size() ||
      Args.size() != Offsets.size() ||
      Args.size() > limits::kMaxBoundSourceCallArgs)
    return std::nullopt;
  for (size_t I = 0; I < Args.size(); ++I)
    if (Offsets[I] != static_cast<int64_t>(I) * Word ||
        (!C.CI.IsIndirect && Args[I].Size != Word))
      return std::nullopt;
  // The format address may itself be reloaded from the adjacent locals.
  // Use the possible value to size the call, then require the scan below
  // to prove that this exact load read the unmodified address.
  size_t FormatSlot = Print.FixedCount - 1;
  const MedOp *FormatLoad = nullptr;
  if (!Args[FormatSlot].isConst()) {
    const auto Def = Deltas.definitions().find(Args[FormatSlot]);
    if (Def.Ambiguous || Def.Block != &C.Blk || !Def.Op ||
        Def.Op->Opcode != NdOp::LOAD || Def.Op->NumInputs != 1 ||
        Def.Op->Output.Size != Word || Args[FormatSlot].Size != Word)
      return std::nullopt;
    const auto Offset = C.CallStackOffset(Def.Op->Inputs[0]);
    if (!Offset || *Offset < Offsets[Print.FixedCount] ||
        *Offset > Offsets.back() || *Offset % Word)
      return std::nullopt;
    FormatSlot = *Offset / Word;
    FormatLoad = Def.Op;
  }
  const auto &Format = Args[FormatSlot];
  if (!Format.isConst() || Format.Size != Word ||
      !isDataAddressProvenance(Format.Provenance))
    return std::nullopt;
  const auto Text = libc::windowsFormatText(*Win32Image, Format.ConstVal, Print,
                                            /*CodeOnly=*/false);
  if (!Text)
    return std::nullopt;
  const auto Tail = libc::windowsPrintfArguments(
      Text->Text, Text->Kind == strings::Encoding::UTF16LE, Word);
  if (!Tail)
    return std::nullopt;
  size_t Required = Print.FixedCount;
  for (const auto &Argument : *Tail)
    Required += Argument.Bytes / Word;
  if (Required >= Args.size() || (FormatLoad && FormatSlot < Required))
    return std::nullopt;

  // At a fixed ESP the outgoing stores may run right up to a local.
  // Verify the complete suffix. Each candidate must have been written
  // before the argument stores, then loaded in full to supply one of
  // those stores. A duplicate value is not evidence of a reload.
  const auto Index = static_cast<size_t>(C.CallIdx);
  const auto Window = std::min(Index, limits::kMaxCallSetupStackProofWork);
  llvm::SmallPtrSet<const MedOp *, 8> Sources;
  struct WordState {
    bool Stored = false;
    bool Reloaded = false;
    unsigned EditedBytes = 0;
  };
  std::vector<WordState> Words(Args.size());
  size_t Seen = 0;
  for (size_t I = Index; I > Index - Window;) {
    const auto &Op = C.Blk.Ops[--I];
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None ||
        (Op.Output.Kind == MedVar::Reg && TRI.isStackPointer(Op.Output.RegOff)))
      return std::nullopt;
    if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1) {
      if (Sources.contains(&Op) && Op.Output.Size == Word)
        if (const auto Offset = C.CallStackOffset(Op.Inputs[0]);
            Offset && *Offset >= Offsets[Required] &&
            *Offset <= Offsets.back() && *Offset % Word == 0) {
          const size_t Slot = *Offset / Word;
          if (Slot != FormatSlot || &Op == FormatLoad)
            Words[Slot].Reloaded = true;
        }
      continue;
    }
    if (isSourceFrameScalarTransfer(Op.Opcode))
      continue;
    if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2)
      return std::nullopt;
    const auto Offset = C.CallStackOffset(Op.Inputs[0]);
    if (!Offset || *Offset < 0 || *Offset >= Offsets.back() + Word)
      return std::nullopt;
    const size_t Slot = *Offset / Word;
    const unsigned At = *Offset % Word;
    const auto &Value = Op.Inputs[1];
    auto &State = Words[Slot];
    if (State.Stored || !Value.Size || At + Value.Size > Word ||
        (Slot >= Required && (Seen < Required || !State.Reloaded)))
      return std::nullopt;
    // A local can be edited before its final reload. Keep the full
    // outgoing store check. Only a local whose earlier whole write and
    // disjoint edits account for every byte can be left out of the call.
    if (Value.Size != Word) {
      if (Slot < Required || Slot == FormatSlot ||
          Reaching(Slot, At, Value) != Value.Size)
        return std::nullopt;
      // For a call through the IAT the scan retains the last narrow
      // write. Match that value before counting earlier edits.
      if (C.CI.IsIndirect && !State.EditedBytes &&
          (Args[Slot].Size != Value.Size || Args[Slot] != Value))
        return std::nullopt;
      State.EditedBytes += Value.Size;
      continue;
    }
    if (State.EditedBytes) {
      if (State.EditedBytes >= Word ||
          State.EditedBytes + Reaching(Slot, 0, Value) != Word)
        return std::nullopt;
    } else if (Args[Slot].Size != Word || Args[Slot] != Value)
      return std::nullopt;
    State.Stored = true;
    // The register allocator can copy a local through another spill
    // before loading the argument. Follow only intact words. An edited
    // copy does not show that the earlier slot supplied the same value.
    if (!State.EditedBytes) {
      const auto Source = Deltas.definitions().find(Value);
      if (!Source.Ambiguous && Source.Block == &C.Blk && Source.Op)
        Sources.insert(Source.Op);
    }
    if (++Seen == Args.size())
      return Required;
  }
  return std::nullopt;
}

void PushedCallWords::record(const MedBlock &Block, size_t Index,
                             std::optional<int64_t> Bytes, bool CallerCleans) {
  Callees.insert_or_assign({position(Block), Index},
                           Callee{Bytes, CallerCleans});
}

void PushedCallWords::invalidate() {
  Events.clear();
  Nodes.clear();
  EntryWords.clear();
}

//===----------------------------------------------------------------------===//
// Events
//===----------------------------------------------------------------------===//

bool PushedCallWords::isStackPointer(const MedVar &V) const {
  return V.Kind == MedVar::Reg && V.Size == Word &&
         TRI.isStackPointer(V.RegOff);
}

void PushedCallWords::collectEvents() {
  Events.assign(Func.Blocks.size(), {});
  // The stack pointer each block starts with: what its PHI says, or what all
  // ways into it agree on.
  struct Entry {
    bool Reached = false;
    std::optional<int64_t> Stack;
  };
  std::vector<Entry> Entries(Func.Blocks.size());
  std::vector<std::optional<std::optional<int64_t>>> Leaves(Func.Blocks.size());
  std::vector<size_t> Pending;
  for (const MedBlock &Block : Func.Blocks) {
    const size_t At = position(Block);
    for (const MedOp &Op : llvm::reverse(Block.Ops))
      if (isStackPointer(Op.Output)) {
        Leaves[At] = Deltas.query(Op.Output);
        break;
      }
    const auto Phi = llvm::find_if(
        Block.Phis, [&](const PhiNode &P) { return isStackPointer(P.Output); });
    if (Phi != Block.Phis.end())
      Entries[At].Stack = Deltas.query(Phi->Output);
    else if (Block.isFunctionEntry(Func.Entry) && Block.Preds.empty())
      Entries[At].Stack = 0;
    if (Phi != Block.Phis.end() || Block.Preds.empty() ||
        Block.isRuntimeEntry()) {
      Entries[At].Reached = true;
      Pending.push_back(At);
    }
  }
  std::vector<bool> Fixed(Func.Blocks.size());
  for (const size_t At : Pending)
    Fixed[At] = true;
  while (!Pending.empty()) {
    const size_t At = Pending.back();
    Pending.pop_back();
    const auto Leaving = Leaves[At] ? *Leaves[At] : Entries[At].Stack;
    for (const int Id : Func.Blocks[At].Succs) {
      const MedBlock *Next = Blocks.first(Id);
      if (!Next || Fixed[position(*Next)])
        continue;
      Entry &Into = Entries[position(*Next)];
      if (Into.Reached && (!Into.Stack || Into.Stack == Leaving))
        continue;
      Into.Stack = Into.Reached ? std::nullopt : Leaving;
      Into.Reached = true;
      Pending.push_back(position(*Next));
    }
  }

  for (const MedBlock &Block : Func.Blocks) {
    std::vector<Event> &List = Events[position(Block)];
    std::optional<int64_t> Stack = Entries[position(Block)].Stack;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        List.push_back({EventKind::Call, I, Stack, std::nullopt});
      } else if (endsCallStackSetup(Op) || Op.Opcode == NdOp::ATOMIC_XCHG ||
                 Op.Opcode == NdOp::ATOMIC_ADD ||
                 Op.Opcode == NdOp::ATOMIC_CMPXCHG ||
                 (Op.Opcode == NdOp::STORE &&
                  (Op.NumInputs != 2 || !Op.Inputs[1].Size ||
                   Op.MemoryOrdering != NdMemoryOrdering::None))) {
        List.push_back({EventKind::Barrier, I, Stack, std::nullopt});
      } else if (Op.Opcode == NdOp::STORE) {
        // No word on the stack lies in a thread's own segment.
        if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          continue;
        const auto Place = Deltas.query(Op.Inputs[0]);
        const bool Anywhere =
            !Place && ((Win32Image && Op.Inputs[0].isConst() &&
                        !storesWin32DataObject(*Win32Image, Op)) ||
                       mayBeMadeFromStackPointer(Op.Inputs[0], TRI,
                                                 Deltas.definitions()));
        List.push_back({Anywhere ? EventKind::Barrier : EventKind::Store, I,
                        Stack, Place});
      }
      if (isStackPointer(Op.Output)) {
        const auto Left = Deltas.query(Op.Output);
        List.push_back({EventKind::Stack, I, Stack, Left});
        Stack = Left;
      }
    }
  }
}

const std::vector<PushedCallWords::Event> &
PushedCallWords::eventsOf(size_t Block) {
  if (Events.empty())
    collectEvents();
  return Events[Block];
}

size_t PushedCallWords::eventAt(size_t Block, size_t Index) {
  const auto &List = eventsOf(Block);
  return static_cast<size_t>(
      llvm::partition_point(List,
                            [&](const Event &E) { return E.Index < Index; }) -
      List.begin());
}

//===----------------------------------------------------------------------===//
// What a call takes
//===----------------------------------------------------------------------===//

/// The bytes a callee pops, which carry the call's address, and those its
/// caller cleans up behind the call before it pushes or calls anything else:
/// what it frees, and what it stores over from the new stack pointer on.
std::pair<int64_t, int64_t> PushedCallWords::poppedAndCleaned(size_t Block,
                                                              size_t At) {
  const Event &Call = eventsOf(Block)[At];
  if (!Call.Stack)
    return {};
  const va_t Address = Func.Blocks[Block].Ops[Call.Index].Addr;
  int64_t Popped = 0, Top = *Call.Stack;
  std::map<int64_t, int64_t> Stores; // from each place to the end
  std::vector<size_t> Seen{Block};
  for (size_t I = At + 1;; ++I) {
    if (I == eventsOf(Block).size()) {
      // A split right behind the call leaves its cleanup to the next block.
      const auto &Succs = Func.Blocks[Block].Succs;
      const MedBlock *Next =
          Succs.size() == 1 ? Blocks.first(Succs.front()) : nullptr;
      if (!Next || Next->Preds.size() != 1 || Next->isRuntimeEntry() ||
          llvm::is_contained(Seen, position(*Next)))
        break;
      Block = position(*Next);
      Seen.push_back(Block);
      I = 0;
      if (eventsOf(Block).empty())
        break;
    }
    const Event &E = eventsOf(Block)[I];
    const MedOp &Op = Func.Blocks[Block].Ops[E.Index];
    if (E.Kind == EventKind::Store) {
      if (E.Place && Op.Opcode == NdOp::STORE) {
        int64_t &End = Stores[*E.Place];
        End = std::max(End, *E.Place + Op.Inputs[1].Size);
      }
      continue;
    }
    if (E.Kind != EventKind::Stack || !E.Place || *E.Place < Top)
      break;
    if (Op.Addr == Address)
      Popped += *E.Place - Top;
    Top = *E.Place;
  }
  int64_t Cleaned = Top;
  for (const auto &[Place, End] : Stores)
    if (Place <= Cleaned)
      Cleaned = std::max(Cleaned, End);
  return {Popped, Cleaned - *Call.Stack - Popped};
}

std::optional<PushedCallWords::Taken> PushedCallWords::takenAt(size_t Block,
                                                               size_t At) {
  const size_t Index = eventsOf(Block)[At].Index;
  const auto [Popped, Cleaned] = poppedAndCleaned(Block, At);
  const auto Known = Callees.find({Block, Index});
  auto Counted = Known == Callees.end() ? std::nullopt : Known->second.Bytes;
  if (!Counted)
    Counted = Routine(Func.Blocks[Block].Ops[Index]);
  if (Popped > 0 || Counted)
    return Taken{std::max(Popped, Counted.value_or(0)), /*FromCallee=*/true,
                 /*IfAlone=*/false};
  if (Cleaned > 0)
    return Taken{Cleaned, /*FromCallee=*/false,
                 /*IfAlone=*/Known == Callees.end() ||
                     !Known->second.CallerCleans};
  return std::nullopt;
}

std::optional<PushedCallWords::Taken>
PushedCallWords::taken(const MedBlock &Block, size_t Index) {
  return takenAt(position(Block), eventAt(position(Block), Index));
}

bool PushedCallWords::takenLater(const MedBlock &Block, size_t Index,
                                 int64_t Place) {
  const auto &List = eventsOf(position(Block));
  for (size_t I = eventAt(position(Block), Index) + 1; I < List.size(); ++I) {
    const Event &E = List[I];
    if (E.Kind == EventKind::Stack && E.Place && *E.Place <= Place)
      continue;
    if (E.Kind == EventKind::Store) {
      const int64_t Bytes =
          Func.Blocks[position(Block)].Ops[E.Index].Inputs[1].Size;
      if (!E.Place || *E.Place >= Place + Word || *E.Place + Bytes <= Place)
        continue;
    }
    if (E.Kind != EventKind::Call || !E.Stack)
      return false;
    const auto Takes = takenAt(position(Block), I);
    if (Takes && Takes->FromCallee && *E.Stack <= Place &&
        Place < *E.Stack + Takes->Bytes)
      return true;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// What a word holds
//===----------------------------------------------------------------------===//

/// Whether the word outlives a write through an address nobody can place: the
/// function handed out none of the word's own, and one of an object below it
/// ends there, since the word was pushed for itself.
bool PushedCallWords::crossesUnplacedWrite(const Event &E, Query &Q) {
  if (!E.Stack)
    return false;
  const auto Kept = Own().keptFrom(*E.Stack);
  if (!Kept || *Kept >= Q.Place + Word)
    return true;
  Q.Pushed = true;
  const auto OfWord = Own().keptFrom(Q.Place);
  return !OfWord || *OfWord >= Q.Place + Word;
}

bool PushedCallWords::crossesCall(size_t Block, size_t At, Query &Q) {
  const Event &E = eventsOf(Block)[At];
  // The cleanup after an indirect Win32 call does not prove which words it
  // consumed. The call setup scan handles a proved stream-slot replacement.
  if (Win32Image && Func.Blocks[Block].Ops[E.Index].Opcode == NdOp::INDIR_CALL)
    return false;
  const auto Takes = takenAt(Block, At);
  if (!E.Stack || !Takes || Q.Place < *E.Stack + Takes->Bytes ||
      (Q.KnownCallees && !Takes->FromCallee) ||
      (Q.High && Takes->Bytes && *E.Stack + Takes->Bytes > *Q.High))
    return false;
  if (Takes->IfAlone)
    Q.High = *E.Stack;
  return crossesUnplacedWrite(E, Q);
}

PushedCallWords::Held PushedCallWords::before(size_t Block, size_t End, Query Q,
                                              unsigned Depth) {
  while (true) {
    const MedBlock &B = Func.Blocks[Block];
    const auto &List = eventsOf(Block);
    // An event index accelerates the search. It must not expand the proof
    // past the same operation budget used by callSetupStackStores.
    size_t Cursor = End == List.size() ? B.Ops.size() : List[End].Index;
    for (size_t I = End; I-- > 0;) {
      const Event &E = List[I];
      const size_t Distance = Cursor - E.Index;
      if (Distance > Remaining)
        return {};
      Remaining -= Distance;
      Cursor = E.Index;
      switch (E.Kind) {
      case EventKind::Barrier:
        return {};
      case EventKind::Call:
        if (!crossesCall(Block, I, Q))
          return {};
        break;
      case EventKind::Stack:
        // Above the stack pointer it was no word of a pending call.
        if (!E.Place || *E.Place > Q.Place)
          return {};
        if (Q.High)
          Q.High = std::max(*Q.High, *E.Place);
        break;
      case EventKind::Store: {
        const MedOp &Op = Func.Blocks[Block].Ops[E.Index];
        if (!E.Place) {
          if (!crossesUnplacedWrite(E, Q))
            return {};
          break;
        }
        const int64_t Bytes = Op.Inputs[1].Size;
        if (*E.Place >= Q.Place + Word || *E.Place + Bytes <= Q.Place)
          break;
        if (Op.Opcode != NdOp::STORE ||
            Op.MemoryOrdering != NdMemoryOrdering::None || *E.Place > Q.Place ||
            *E.Place + Bytes < Q.Place + Word)
          return {};
        // A spill through the frame pointer can coincide with SP just
        // above a chain of pushes. Where a push is required, its store
        // must use the stack pointer itself.
        if (Q.Pushed && (E.Place != E.Stack || !isStackPointer(Op.Inputs[0])))
          return {};
        return Stored{Op.Inputs[1], static_cast<uint16_t>(Q.Place - *E.Place)};
      }
      }
    }

    // Another entry inside the block bypasses what is stored before it.
    const auto Root = B.Role == MedBlockRole::EntryLoopHeader
                          ? Func.ModuleAnalysisRoots.upper_bound(B.StartAddr)
                          : Func.ModuleAnalysisRoots.lower_bound(B.StartAddr);
    if (Remaining <= Cursor || B.Preds.empty() || B.isRuntimeEntry() ||
        B.isFunctionEntry(Func.Entry) ||
        (B.Role != MedBlockRole::PredicatedEffect &&
         Root != Func.ModuleAnalysisRoots.end() &&
         (*Root == B.StartAddr || *Root < B.EndAddr)))
      return {};
    Remaining -= Cursor + 1;
    if (B.Preds.size() == 1) {
      const MedBlock *Pred = Blocks.first(B.Preds.front());
      if (!Pred || llvm::count(Pred->Succs, B.Id) != 1)
        return {};
      Block = position(*Pred);
      End = eventsOf(Block).size();
      continue;
    }

    const auto [Known, New] = EntryWords.try_emplace({Block, Q}, Nodes.size());
    if (!New)
      return Known->second;
    const size_t Index = Nodes.size();
    Nodes.push_back({B.Id, {}, std::nullopt});
    llvm::SmallSet<int, 4> Incoming;
    for (const int Id : B.Preds) {
      const MedBlock *Pred = Blocks.first(Id);
      Held Arg;
      // Two edges from one block have no value of their own each.
      if (Pred && Incoming.insert(Id).second &&
          Depth < limits::kCallArgStoreAddressDepth &&
          llvm::count(Pred->Succs, B.Id) == 1)
        Arg = before(position(*Pred), eventsOf(position(*Pred)).size(), Q,
                     Depth + 1);
      if (std::holds_alternative<std::monostate>(Arg)) {
        Nodes[Index].Same = Held();
        return {};
      }
      Nodes[Index].Args.emplace_back(Id, std::move(Arg));
    }
    return Index;
  }
}

PushedCallWords::Held PushedCallWords::resolve(Held Word) const {
  while (const auto *Index = std::get_if<size_t>(&Word)) {
    if (!Nodes[*Index].Same)
      break;
    Word = Held(*Nodes[*Index].Same);
  }
  return Word;
}

/// Drops the joins from \p First on that bring together one word only, as a
/// loop's head does that leaves it alone, and those that miss one.
void PushedCallWords::settle(size_t First) {
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (size_t I = First; I < Nodes.size(); ++I) {
      if (Nodes[I].Same)
        continue;
      std::optional<Held> Only;
      bool Several = false, Lost = false;
      for (const auto &[Pred, Arg] : Nodes[I].Args) {
        const Held Word = resolve(Arg);
        const auto *Join = std::get_if<size_t>(&Word);
        if (Join && *Join == I)
          continue;
        Lost |= std::holds_alternative<std::monostate>(Word);
        Several |= Only && *Only != Word;
        Only = Word;
      }
      if (!Lost && Several)
        continue;
      Nodes[I].Same = Lost || !Only ? Held() : *Only;
      Changed = true;
    }
  }
}

std::optional<size_t>
PushedCallWords::exportJoin(size_t Index, const Terms &Wanted,
                            CallSetupStackJoins &Joins,
                            ExportedJoins &Exported) const {
  // Nothing yet: a join that needs itself is no value the call can take.
  const auto [Known, New] = Exported.try_emplace(Index);
  if (!New)
    return Known->second;
  CallSetupStackJoin Join{
      Nodes[Index].BlockId, static_cast<uint16_t>(Word), {}};
  for (const auto &[Pred, Arg] : Nodes[Index].Args) {
    const Held Value = resolve(Arg);
    if (const auto *Inner = std::get_if<size_t>(&Value)) {
      const auto At = exportJoin(*Inner, Wanted, Joins, Exported);
      if (!At)
        return std::nullopt;
      Join.Args.emplace_back(Pred, *At);
      continue;
    }
    const auto *Whole = std::get_if<Stored>(&Value);
    if (!Whole || Whole->Offset || Whole->Value.Size != Word ||
        !Wanted.Accepts(Whole->Value))
      return std::nullopt;
    Join.Args.emplace_back(Pred, Whole->Value);
  }
  Joins.Nodes.push_back(std::move(Join));
  return Exported[Index] = Joins.Nodes.size() - 1;
}

std::optional<PushedCallWords::Reaching>
PushedCallWords::reaching(const MedBlock &Block, size_t Index, int64_t Place,
                          const Terms &Wanted, CallSetupStackJoins &Joins) {
  // The return address and incoming argument area already belong to the
  // caller. They have no pushed-word lifetime in this function.
  if (!Blocks.unique() || Place > -Word)
    return std::nullopt;
  Remaining = limits::kMaxCallSetupStackProofWork;
  const size_t First = Nodes.size();
  Held Word =
      before(position(Block), eventAt(position(Block), Index),
             {Place, Wanted.Pushed, Wanted.KnownCallees, std::nullopt}, 0);
  settle(First);
  Word = resolve(std::move(Word));
  if (const auto *One = std::get_if<Stored>(&Word)) {
    if (!Wanted.Accepts(One->Value))
      return std::nullopt;
    return Reaching{One->Value, One->Offset, std::nullopt};
  }
  if (const auto *Join = std::get_if<size_t>(&Word)) {
    ExportedJoins Exported;
    if (const auto At = exportJoin(*Join, Wanted, Joins, Exported))
      return Reaching{MedVar(), 0, *At};
  }
  return std::nullopt;
}
