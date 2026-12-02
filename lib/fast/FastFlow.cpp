//===- FastFlow.cpp - Register flow between blocks ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Liveness of register cells across the blocks of one function.
///
//===----------------------------------------------------------------------===//

#include "FastFlow.h"

#include "neverd/fast/Limits.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <optional>

using namespace neverd;
using namespace neverd::fast;

unsigned FunctionFlow::track(uint32_t Cell) {
  uint8_t &Index = CellIndex[Cell];
  if (Index == Unread) {
    if (Tracked.size() < 64) {
      Index = static_cast<uint8_t>(Tracked.size());
      Tracked.push_back(Cell);
    } else {
      Index = Untracked;
      Overflowed.push_back(Cell);
    }
  }
  return Index;
}

ArgumentShape FunctionFlow::arguments(const Statement &S) const {
  // A callee whose parameters are known takes those; a variadic one takes
  // at least the ones it names.
  ArgumentShape Shape;
  bool Later = false;
  // The address of a result: a callee whose body was read says whether it
  // takes one. Of any other, a register the block set for the call and
  // nothing else read is passed; one whose facts are still to come reads
  // whatever the block set.
  bool AddressKnown = false;
  const CalleeFacts *Callee =
      Facts && S.A == NoValue ? Facts->find(S.Target, S.ThroughSlot) : nullptr;
  if (Facts && S.A == NoValue && !Callee)
    Later = !S.ThroughSlot && Facts->Later && Facts->Later->count(S.Target);
  if (Callee && Callee->ResultAddressKnown)
    AddressKnown = true;
  const bool Address = AddressKnown ? Callee->Arguments.ResultAddress
                       : Later      ? (S.ResultAddress & AddressWritten) != 0
                                    : (S.ResultAddress & AddressUnread) != 0;
  if (Callee && Callee->ArgumentsKnown) {
    Shape = Callee->Arguments;
    Shape.ResultAddress = Address;
    if (!Callee->Variadic)
      return Shape;
  }
  Shape.ResultAddress = Address;
  // Where the convention passes arguments on the stack, a register
  // carries one only to a function of the image whose own code reads it:
  // nothing else is passed one, whatever the block left in a register.
  if (Registers.ArgumentsOnStack && !Later)
    return Shape;
  // Otherwise the cells set for it. The leading cells the block wrote
  // are. So is a value the block wrote to an argument cell and nothing
  // read before the call: no other path leaves the block between the two,
  // and the call leaves the cell undefined. The convention fills the cells
  // in order, so the cells below such a one are passed too, while each
  // holds something: what was set since the last call on every path, or
  // what the function itself was passed. A callee whose own facts are
  // still to come may keep a register its caller set for later, which
  // only the leading cells do not mistake for an argument.
  const unsigned Integers = Registers.IntegerArguments.size();
  const unsigned Floats = Registers.FloatArguments.size();
  const uint16_t Set =
      S.ArgumentsWritten | (S.ArgumentsInherited & SetIn[S.Block]);
  const uint16_t Holds = Set | [&] {
    // The positions forwarded() numbers, as the snapshot numbers them.
    const uint16_t Passed = forwarded(S);
    return uint16_t((Passed & 0xff) | ((Passed >> 8) << Integers));
  }();
  // The padding before an argument of two registers: an odd integer cell
  // that was not set, below two that were. Where it still holds what the
  // function was passed it may be an argument passed on instead, which it
  // is taken for only if the function reads that argument anyway; while
  // the reads are still being counted it is taken for padding, so that
  // the padding of a call does not make an argument of its caller.
  const unsigned Named = Shape.Integers;
  auto Padding = [&](unsigned I) {
    if (!Registers.PadsArgumentPairs || !(I & 1) || I < Named ||
        I + 2 >= Integers || ((Set >> I) & 1) || ((Set >> (I + 1)) & 3) != 3)
      return false;
    return !Analyzed || EntryBlock == NoBlock || !((Holds >> I) & 1) ||
           !liveIn(EntryBlock, Registers.IntegerArguments[I]);
  };
  auto Count = [&](unsigned First, unsigned Cells) {
    unsigned Leading = 0, Proven = 0;
    while (Leading < Cells && (S.ArgumentsWritten >> (First + Leading)) & 1)
      ++Leading;
    if (Later)
      return Leading;
    for (unsigned I = 0; I < Cells && (((Holds >> (First + I)) & 1) ||
                                       (First == 0 && Padding(I)));
         ++I)
      if ((S.ArgumentsUnread >> (First + I)) & 1)
        Proven = I + 1;
    return std::max(Leading, Proven);
  };
  Shape.Integers = std::max(Shape.Integers, Count(0, Integers));
  Shape.Floats = std::max(Shape.Floats, Count(Integers, Floats));
  if (!Later)
    for (unsigned I = 1; I < Shape.Integers; I += 2)
      if (Padding(I))
        Shape.Skipped |= uint8_t(1) << I;
  return Shape;
}

uint16_t FunctionFlow::listed(const Statement &S) const {
  const ArgumentShape Shape = arguments(S);
  return static_cast<uint16_t>(
      (((1u << Shape.Integers) - 1) & ~unsigned(Shape.Skipped)) |
      (((1u << Shape.Floats) - 1) << Registers.IntegerArguments.size()));
}

uint16_t FunctionFlow::passed(const Statement &S) const {
  const uint16_t Set =
      S.ArgumentsWritten | (S.ArgumentsInherited & SetIn[S.Block]);
  const CalleeFacts *Callee =
      Facts && S.A == NoValue ? Facts->find(S.Target, S.ThroughSlot) : nullptr;
  if (!Callee && Facts && S.A == NoValue && !S.ThroughSlot && Facts->Later &&
      Facts->Later->count(S.Target))
    return Set;
  const uint16_t Counted = listed(S);
  // A callee with known parameters reads those and no more.
  return Callee && Callee->ArgumentsKnown && !Callee->Variadic ? Counted
                                                               : Counted | Set;
}

bool FunctionFlow::forwardsResultAddress(const Statement &S) const {
  // As forwarded(): neither the block nor any path to it wrote the cell.
  if (!(S.ResultAddress & AddressInherited))
    return false;
  const uint8_t Index = CellIndex[Registers.ResultAddress];
  return Index == Unread ||
         (Index != Untracked && !((WrittenIn[S.Block] >> Index) & 1));
}

ArgumentShape FunctionFlow::parameters(const FunctionGraph &Graph) const {
  ArgumentShape Shape;
  if (Graph.Entry == NoBlock)
    return Shape;
  Shape.ResultAddress = Registers.ResultAddress != UINT32_MAX &&
                        liveIn(Graph.Entry, Registers.ResultAddress);
  for (unsigned I = 0; I < Registers.IntegerArguments.size(); ++I)
    if (liveIn(Graph.Entry, Registers.IntegerArguments[I]))
      Shape.Integers = I + 1;
  // The padding before an argument of two registers the function names:
  // an odd cell it does not read, below one it does.
  if (Registers.PadsNamedArgumentPairs)
    for (unsigned I = 1; I + 1 < Shape.Integers; I += 2)
      if (!liveIn(Graph.Entry, Registers.IntegerArguments[I]) &&
          liveIn(Graph.Entry, Registers.IntegerArguments[I + 1]))
        Shape.Skipped |= uint8_t(1) << I;
  // Where the registers are not filled in order, every one below the
  // last it reads that it does not read is one it is not passed.
  if (Registers.TakesAnyArgumentRegister)
    for (unsigned I = 0; I + 1 < Shape.Integers && I < 8; ++I)
      if (!liveIn(Graph.Entry, Registers.IntegerArguments[I]))
        Shape.Skipped |= uint8_t(1) << I;
  for (unsigned I = 0; I < Registers.FloatArguments.size(); ++I)
    if (liveIn(Graph.Entry, Registers.FloatArguments[I]))
      Shape.Floats = I + 1;
  return Shape;
}

uint16_t FunctionFlow::forwarded(const Statement &S) const {
  // A cell the block neither wrote nor lost to a call before the transfer,
  // and that nothing on any path to the block wrote, still holds what the
  // function was passed.
  uint16_t Mask = 0;
  const unsigned Integers = Registers.IntegerArguments.size();
  const unsigned Floats = Registers.FloatArguments.size();
  auto Unwritten = [&](uint32_t Cell) {
    const uint8_t Index = CellIndex[Cell];
    return Index == Unread ||
           (Index != Untracked && !((WrittenIn[S.Block] >> Index) & 1));
  };
  for (unsigned I = 0; I < Integers; ++I)
    if (((S.ArgumentsInherited >> I) & 1) &&
        Unwritten(Registers.IntegerArguments[I]))
      Mask |= uint16_t(1) << I;
  for (unsigned I = 0; I < Floats; ++I)
    if (((S.ArgumentsInherited >> (Integers + I)) & 1) &&
        Unwritten(Registers.FloatArguments[I]))
      Mask |= uint16_t(1) << (8 + I);
  return Mask;
}

bool FunctionFlow::returnsInteger(const Statement &S) const {
  return Registers.IntegerResult != UINT32_MAX &&
         writtenBefore(S.Block, Registers.IntegerResult) && !returnsFloat(S);
}

bool FunctionFlow::returnsFloat(const Statement &S) const {
  if (Registers.FloatResult == UINT32_MAX)
    return false;
  if (StackResult >= 0)
    return StackResult == 1;
  if (!writtenBefore(S.Block, Registers.FloatResult))
    return false;
  if (Registers.IntegerResult == UINT32_MAX ||
      !writtenBefore(S.Block, Registers.IntegerResult))
    return true;
  return FloatUnread[S.Block] && !IntegerUnread[S.Block];
}

void FunctionFlow::markUses(const FunctionGraph &Graph,
                            const FunctionBody &Body) {
  // What something reads, as the reads counted have it: a statement, a
  // register a later block reads, or a value that is itself read. A
  // register given back what was stored, where nothing reads it after, is
  // none of these. Bit 0: read as a value. Bit 1: read as the address of
  // a load or a store.
  const size_t Nodes = Values.size();
  Used.assign(Nodes, 0);
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    for (const Statement &S : Body.statements(B)) {
      if (S.Kind == StatementKind::Store) {
        Used[S.A] |= 2;
        Used[S.B] |= 1;
        continue;
      }
      forEachUse(Body, S, [&](Value V) { Used[V] |= 1; });
    }
    // The stack pointer is an address of the frame wherever it is read.
    for (const CellValue &Out : Body.outs(B))
      if (Out.Cell != Registers.StackPointer && liveOut(Id, Out.Cell))
        Used[Out.V] |= 1;
  }
  for (Value V = static_cast<Value>(Nodes); V-- > 1;) {
    if (!Used[V])
      continue;
    const ValueNode &N = Values.node(V);
    switch (N.Kind) {
    case ValueKind::Load:
      Used[N.A] |= 2;
      break;
    case ValueKind::Operation:
      Used[N.A] |= 1;
      Used[N.B] |= 1;
      Used[N.C] |= 1;
      break;
    case ValueKind::Piece:
      Used[N.A] |= 1;
      Used[N.B] |= 1;
      break;
    default:
      break;
    }
  }
}

bool FunctionFlow::slotsHold(const FunctionGraph &Graph,
                             const FunctionBody &Body,
                             llvm::ArrayRef<Assumptions::Slot> Slots) {
  if (Slots.empty())
    return true;
  const unsigned Word = Registers.AddressBytes;
  const auto Holds = [&](Value V, const Assumptions::Slot &Slot) {
    const ValueNode &N = Values.node(V);
    return N.Kind == ValueKind::Constant && N.Size == Word &&
           Values.constantBits(V) == Slot.Bits && N.Aux == Slot.Address;
  };
  // The words the block stored into the frame since its last call.
  llvm::SmallVector<int64_t, 16> Stored;
  llvm::SmallVector<uint8_t, 2> Found(Slots.size(), 0);
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    // Every store and every call has to be placed in the frame. Where
    // the stack pointer is not a known address of it as the block starts
    // or ends, a store through a computed address may be one through the
    // stack pointer, and so may what a call is passed.
    Stored.clear();
    const bool Placed =
        llvm::any_of(Body.known(B),
                     [&](const CellValue &Known) {
                       return Known.Cell == Registers.StackPointer &&
                              Values.isStack(Known.V);
                     }) &&
        llvm::none_of(Body.outs(B), [&](const CellValue &Out) {
          return Out.Cell == Registers.StackPointer && !Values.isStack(Out.V);
        });
    for (const Statement &S : Body.statements(B)) {
      if (S.Kind == StatementKind::Store) {
        // A store through a computed address is otherwise one through a
        // value, which the last test of this function is about.
        if (S.Space != 0 || !Values.isStack(S.A)) {
          if (!Placed)
            return false;
          continue;
        }
        const int64_t At = Values.stackOffset(S.A);
        for (size_t K = 0; K < Slots.size(); ++K) {
          const Assumptions::Slot &Slot = Slots[K];
          if (At >= Slot.Offset + int64_t(Word) ||
              Slot.Offset >= At + int64_t(S.Size))
            continue;
          // Nothing else is stored to the slot, nor to a part of it.
          if (At != Slot.Offset || S.Size != Word || !Holds(S.B, Slot))
            return false;
          if (S.Address == Slot.StoreAt)
            Found[K] = 1;
        }
        if (S.Size == Word)
          Stored.push_back(At);
        continue;
      }
      if (S.Kind != StatementKind::Call && S.Kind != StatementKind::Intrinsic &&
          S.Kind != StatementKind::Atomic)
        continue;
      if (!Placed)
        return false;
      if (S.Kind != StatementKind::Call)
        continue;
      // What lies below the stack pointer at a call is the callee's frame,
      // and the words it is passed are the callee's own to change: those
      // the call lists, and those the block stored from the stack pointer
      // up without a gap, which is all that is known of a callee whose
      // facts are still to come. So the two passes ask the same of a slot
      // wherever a call shows what it passes.
      const llvm::ArrayRef<Value> Operands = Body.operands(S);
      const Value Top = Operands[Operands.size() - S.StackArguments - 1];
      if (!Values.isStack(Top))
        return false;
      unsigned Words = S.StackArguments;
      for (unsigned K = 0; K < fast::limits::kMaxStackArguments; ++K) {
        if (!llvm::is_contained(Stored,
                                Values.stackOffset(Top) + int64_t(K) * Word))
          break;
        Words = std::max(Words, K + 1);
      }
      const int64_t Base = Values.stackOffset(Top) + int64_t(Words) * Word;
      for (const Assumptions::Slot &Slot : Slots)
        if (Slot.Offset < Base)
          return false;
      Stored.clear();
    }
  }
  if (llvm::is_contained(Found, 0))
    return false;
  // An address reaches up from where it points: none at or below a slot
  // is a value of its own.
  int64_t Highest = INT64_MIN;
  for (const Assumptions::Slot &Slot : Slots)
    Highest = std::max(Highest, Slot.Offset + int64_t(Word) - 1);
  markUses(Graph, Body);
  for (Value V = 1; V < Values.size(); ++V)
    if ((Used[V] & 1) && Values.isStack(V) && Values.stackOffset(V) <= Highest)
      return false;
  return true;
}

bool FunctionFlow::findUnreadStores(const FunctionGraph &Graph,
                                    const FunctionBody &Body) {
  // The stores of an argument cell's incoming value into the frame: where
  // each goes and which statement it is. What is stored says how far a
  // frame address that is a value of its own reaches against it.
  enum class Holds : uint8_t {
    // Nothing the program computed: an argument register pushed for the
    // room, or the address a call of the next instruction pushes. Only a
    // read of the slot itself, or its own address, is against it.
    Nothing,
    // A word the function called is known to take. An address reaches
    // up from where it points, so one at or below the word is against it.
    TakenWord,
    // A word the call only shows, which may be a variable of the frame
    // that lies right above the words passed: any frame address at all
    // is against it.
    ShownWord,
  };
  struct Candidate {
    int64_t Offset;
    unsigned Size;
    uint32_t Statement;
    Holds What;
  };
  llvm::SmallVector<Candidate, 8> Candidates;
  const auto IsArgument = [&](uint32_t Cell) {
    return llvm::is_contained(Registers.IntegerArguments, Cell) ||
           llvm::is_contained(Registers.FloatArguments, Cell);
  };
  // Where arguments are passed on the stack, the stores of the words a
  // transfer lists as well: the block's last store of each word before
  // the transfer, of the value listed. The text passes the value there.
  const unsigned Word = Registers.AddressBytes;
  struct Stored {
    int64_t Offset;
    uint32_t Statement;
  };
  llvm::SmallVector<Stored, 16> Latest;
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    Latest.clear();
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount; ++I) {
      const Statement &S = Body.Statements[I];
      if (S.StackArguments != 0) {
        const llvm::ArrayRef<Value> Operands = Body.operands(S);
        const unsigned First = Operands.size() - S.StackArguments;
        // The words start at the stack pointer, or past the address the
        // function's own caller is returned to where the transfer leaves.
        if (const Value Top = Operands[First - 1]; Values.isStack(Top)) {
          const int64_t Base = Values.stackOffset(Top) +
                               (S.Kind == StatementKind::Call ? 0 : Word);
          for (unsigned K = 0; K < S.StackArguments; ++K)
            for (const Stored &Slot : Latest)
              if (Slot.Offset == Base + int64_t(K) * Word &&
                  Body.Statements[Slot.Statement].B == Operands[First + K])
                Candidates.push_back({Slot.Offset, Word, Slot.Statement,
                                      K < S.StackArgumentsTaken
                                          ? Holds::TakenWord
                                          : Holds::ShownWord});
        }
      }
      if (S.Kind != StatementKind::Store) {
        // Past a call the words are the callee's to change.
        if (S.Kind == StatementKind::Call)
          Latest.clear();
        continue;
      }
      if (S.Space != 0 || !Values.isStack(S.A))
        continue;
      const int64_t At = Values.stackOffset(S.A);
      if (Registers.ArgumentsOnStack) {
        llvm::erase_if(Latest, [&](const Stored &Slot) {
          return Slot.Offset < At + int64_t(S.Size) &&
                 At < Slot.Offset + int64_t(Word);
        });
        if (S.Size == Word)
          Latest.push_back({At, I});
      }
      // The address a call of the next instruction pushes for the code
      // there to take: the text has the address where that code uses it.
      if (S.PushesNextAddress)
        Candidates.push_back({At, S.Size, I, Holds::Nothing});
      if (!Registers.PushesUnreadArguments)
        continue;
      const ValueNode &Stored = Values.node(S.B);
      if (Stored.Kind == ValueKind::Entry && Stored.B == Id &&
          S.Size == Registers.cellBytes(Stored.A) && IsArgument(Stored.A) &&
          !writtenOnEntry(Id, Stored.A))
        Candidates.push_back({At, S.Size, I, Holds::Nothing});
    }
  }
  if (Candidates.empty())
    return false;
  const size_t Nodes = Values.size();
  markUses(Graph, Body);
  // A slot something reads, or whose address is a value of its own, is no
  // such store's.
  const auto Spoil = [&](int64_t Offset, unsigned Size) {
    llvm::erase_if(Candidates, [&](const Candidate &C) {
      return Offset < C.Offset + int64_t(C.Size) &&
             C.Offset < Offset + int64_t(Size);
    });
  };
  // The lowest frame address that is a value of its own, where any is.
  std::optional<int64_t> Lowest;
  for (Value V = 1; V < Nodes && !Candidates.empty(); ++V) {
    if (!Used[V])
      continue;
    const ValueNode &N = Values.node(V);
    if (N.Kind == ValueKind::Load && N.Aux == 0 && Values.isStack(N.A))
      Spoil(Values.stackOffset(N.A), N.Size);
    if ((Used[V] & 1) && Values.isStack(V)) {
      const int64_t At = Values.stackOffset(V);
      Spoil(At, 1);
      Lowest = Lowest ? std::min(*Lowest, At) : At;
    }
  }
  if (Lowest)
    llvm::erase_if(Candidates, [&](const Candidate &C) {
      return C.What == Holds::ShownWord ||
             (C.What == Holds::TakenWord &&
              C.Offset + int64_t(C.Size) > *Lowest);
    });
  if (Candidates.empty())
    return false;
  UnreadStore.assign(Body.Statements.size(), 0);
  for (const Candidate &C : Candidates)
    UnreadStore[C.Statement] = 1;
  return true;
}

void FunctionFlow::analyze(const FunctionGraph &Graph, const FunctionBody &Body,
                           const CallFacts *Known) {
  Facts = Known;
  Analyzed = false;
  EntryBlock = Graph.Entry;
  // Every cell the function before this one gave a place, or found no
  // place for, starts again as unread.
  for (uint32_t Cell : Tracked)
    CellIndex[Cell] = Unread;
  for (uint32_t Cell : Overflowed)
    CellIndex[Cell] = Unread;
  Tracked.clear();
  Overflowed.clear();
  CellIndex.resize(Registers.CellCount, Unread);

  // Nodes are made after their operands, so one pass in order gives each
  // the cells it reads.
  const size_t Nodes = Values.size();
  Leaves.assign(Nodes, 0);
  for (Value V = 1; V < Nodes; ++V) {
    const ValueNode &N = Values.node(V);
    switch (N.Kind) {
    case ValueKind::Entry:
      if (const unsigned Index = track(N.A); Index < 64)
        Leaves[V] = uint64_t(1) << Index;
      break;
    case ValueKind::Load:
      Leaves[V] = Leaves[N.A];
      break;
    case ValueKind::Operation:
      Leaves[V] = Leaves[N.A] | Leaves[N.B] | Leaves[N.C];
      break;
    case ValueKind::Piece:
      Leaves[V] = Leaves[N.A] | Leaves[N.B];
      break;
    default:
      break;
    }
  }

  // The cells that carry results, and those a block writes, have a place
  // in the masks whether or not anything reads their incoming value.
  for (uint32_t Cell : {Registers.IntegerResult, Registers.IntegerResultHigh,
                        Registers.FloatResult})
    if (Cell != UINT32_MAX)
      track(Cell);
  for (uint32_t Id : Graph.Order)
    for (const CellValue &Out : Body.outs(Body.Blocks[Id]))
      track(Out.Cell);

  uint64_t Results = 0;
  for (unsigned I = 0; I < Tracked.size(); ++I)
    if (Tracked[I] == Registers.IntegerResult ||
        Tracked[I] == Registers.IntegerResultHigh ||
        Tracked[I] == Registers.FloatResult)
      Results |= uint64_t(1) << I;
  // By block: the tracked cells that hold, where it ends, what a call left.
  auto LeftByCalls = [&](const BlockBody &B) {
    uint64_t Mask = 0;
    if (B.LastCall == NoStatement)
      return Mask;
    for (unsigned I = 0; I < Tracked.size(); ++I) {
      const uint32_t Cell = Tracked[I];
      if (Cell < 64 ? (B.Lost >> Cell) & 1
                    : B.WideLost && !Registers.CallPreserved[Cell])
        Mask |= uint64_t(1) << I;
    }
    return Mask;
  };

  const size_t Blocks = Graph.Blocks.size();
  CallWrites.assign(Blocks, 0);
  for (uint32_t Id : Graph.Order)
    CallWrites[Id] = LeftByCalls(Body.Blocks[Id]);
  Writes.assign(Blocks, 0);
  WrittenOut.assign(Blocks, 0);
  WrittenIn.assign(Blocks, 0);
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    for (const CellValue &Out : Body.outs(B))
      if (const unsigned Index = CellIndex[Out.Cell]; Index < 64)
        Writes[Id] |= uint64_t(1) << Index;
  }
  // Written on some path: forward, to a fixed point. A call writes the
  // cells its convention returns results in.
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (uint32_t Id : Graph.Order) {
      uint64_t In = 0;
      for (uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
        In |= WrittenOut[Pred];
      WrittenIn[Id] = In;
      const uint64_t Out = In | Writes[Id] | (CallWrites[Id] & Results);
      if (Out != WrittenOut[Id]) {
        WrittenOut[Id] = Out;
        Changed = true;
      }
    }
  }

  // What the result cells hold where a block ends: what an instruction
  // wrote and nothing read since. For the integer one on some path, from
  // nowhere; for the floating one on every path, from everywhere but where
  // the function starts and where unwinding enters it.
  auto StillUnread = [](uint8_t Use, bool In) {
    if (Use & ResultWritten)
      return !(Use & ResultReadSince);
    return !(Use & ResultLeftByCall) && In && !(Use & ResultReadFirst);
  };
  IntegerUnread.assign(Blocks, 0);
  FloatUnread.assign(Blocks, 1);
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (uint32_t Id : Graph.Order) {
      const llvm::ArrayRef<uint32_t> Preds = Graph.preds(Graph.Blocks[Id]);
      bool Integer = false;
      bool Float = Id != Graph.Entry && !Preds.empty();
      for (uint32_t Pred : Preds) {
        Integer |= IntegerUnread[Pred] != 0;
        Float &= FloatUnread[Pred] != 0;
      }
      const BlockBody &B = Body.Blocks[Id];
      const uint8_t IntegerOut = StillUnread(B.ResultUses[0], Integer);
      const uint8_t FloatOut = StillUnread(B.ResultUses[1], Float);
      if (IntegerOut != IntegerUnread[Id] || FloatOut != FloatUnread[Id]) {
        IntegerUnread[Id] = IntegerOut;
        FloatUnread[Id] = FloatOut;
        Changed = true;
      }
    }
  }

  // Set for a call on every path: forward, to a fixed point, from all
  // set everywhere but where the function starts and where unwinding
  // enters it.
  SetIn.assign(Blocks, 0xffff);
  SetOut.assign(Blocks, 0xffff);
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (uint32_t Id : Graph.Order) {
      const llvm::ArrayRef<uint32_t> Preds = Graph.preds(Graph.Blocks[Id]);
      uint16_t In = Id == Graph.Entry || Preds.empty() ? 0 : 0xffff;
      for (uint32_t Pred : Preds)
        In &= SetOut[Pred];
      const BlockBody &B = Body.Blocks[Id];
      const uint16_t Out = (In & ~B.ArgumentsLost) | B.ArgumentsSet;
      if (In != SetIn[Id] || Out != SetOut[Id]) {
        SetIn[Id] = In;
        SetOut[Id] = Out;
        Changed = true;
      }
    }
  }

  UnreadStore.clear();
  Last.assign(Blocks, 0);
  for (uint32_t Id : Graph.Order) {
    bool Followed = false;
    Graph.forEachSuccessor(Graph.Blocks[Id],
                           [&](uint32_t) { Followed = true; });
    const llvm::ArrayRef<Statement> Statements =
        Body.statements(Body.Blocks[Id]);
    Last[Id] =
        !Followed && !(!Statements.empty() &&
                       Statements.back().Kind == StatementKind::ComputedJump &&
                       Statements.back().Jump == JumpKind::Unresolved);
  }
  // What is read, with every store taken to read what it stores; and once
  // more where that shows a store of an argument to be one nothing reads.
  for (bool Again = true; Again;) {
    // What each block's statements read, whatever is live after it.
    Reads.assign(Blocks, 0);
    for (uint32_t Id : Graph.Order) {
      uint64_t Mask = 0;
      for (const Statement &S : Body.statements(Body.Blocks[Id]))
        forEachUse(Body, S, [&](Value V) { Mask |= Leaves[V]; });
      Reads[Id] = Mask;
    }

    LiveOut.assign(Blocks, 0);
    LiveIn.assign(Blocks, 0);
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (uint32_t Id : llvm::reverse(Graph.Order)) {
        const Block &G = Graph.Blocks[Id];
        const BlockBody &B = Body.Blocks[Id];
        uint64_t Out = 0;
        Graph.forEachSuccessor(G, [&](uint32_t S) { Out |= LiveIn[S]; });
        // A computed jump whose destinations are unknown may go to code
        // that reads anything.
        const llvm::ArrayRef<Statement> Statements = Body.statements(B);
        if (!Statements.empty() &&
            Statements.back().Kind == StatementKind::ComputedJump &&
            Statements.back().Jump == JumpKind::Unresolved)
          Out = ~uint64_t(0);
        uint64_t In = Reads[Id];
        uint64_t Defined = Writes[Id];
        for (const CellValue &Value : Body.outs(B))
          if (const unsigned Index = CellIndex[Value.Cell];
              Index < 64 && ((Out >> Index) & 1))
            In |= Leaves[Value.V];
        Defined |= CallWrites[Id];
        In |= Out & ~Defined;
        if (Out != LiveOut[Id] || In != LiveIn[Id]) {
          LiveOut[Id] = Out;
          LiveIn[Id] = In;
          Changed = true;
        }
      }
    }
    Again = (Registers.PushesUnreadArguments || Registers.ArgumentsOnStack) &&
            UnreadStore.empty() && findUnreadStores(Graph, Body);
  }
  Analyzed = true;
}
