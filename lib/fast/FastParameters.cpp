//===- FastParameters.cpp - What a function reads of its arguments --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastParameters.h"

#include "neverd/fast/Limits.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/bit.h"

#include <algorithm>
#include <optional>

using namespace neverd;
using namespace neverd::fast;

ParameterReads::ParameterReads(const BinaryImage &Image,
                               const RegisterModel &Registers,
                               const ValueGraph &Values)
    : Image(Image), Registers(Registers), Values(Values) {
  PositionOf.assign(Registers.CellCount, 0);
  for (unsigned P = 0; P < Registers.IntegerArguments.size() && P < 255; ++P)
    if (const uint32_t Cell = Registers.IntegerArguments[P];
        Cell < PositionOf.size())
      PositionOf[Cell] = static_cast<uint8_t>(P + 1);
}

bool ParameterReads::isArgument(Value V, unsigned &Position,
                                bool Variable) const {
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Entry || N.A >= PositionOf.size() ||
      !PositionOf[N.A])
    return false;
  // What a landing pad no path reaches starts with in a register the
  // unwinder sets is nothing the function was passed.
  if (N.B < Graph->Blocks.size() && Graph->Blocks[N.B].LandingPad &&
      Graph->Blocks[N.B].PredCount == 0 && Registers.sharedAtLandingPads(N.A))
    return false;
  Position = PositionOf[N.A] - 1u;
  // The block the function starts with runs first with what it was
  // passed, whatever it is entered with again.
  return Variable || N.B == Graph->Entry || arrives(N.A, N.B, /*Copy=*/false);
}

void ParameterReads::findCopies() {
  Copies.clear();
  const uint32_t Start = Graph->Entry;
  if (Start == NoBlock)
    return;
  for (const CellValue &Left : Body->outs(Body->Blocks[Start])) {
    const ValueNode &Held = Values.node(Left.V);
    // Another register, of the ones no call gives a result in or takes an
    // argument in.
    if (Held.Kind != ValueKind::Entry || Held.B != Start ||
        Held.A == Left.Cell || Held.A >= PositionOf.size() ||
        !PositionOf[Held.A] || Left.Cell >= PositionOf.size() ||
        PositionOf[Left.Cell] || Left.Cell == Registers.IntegerResult ||
        Left.Cell == Registers.IntegerResultHigh ||
        Left.Cell == Registers.FloatResult ||
        Registers.cellBytes(Left.Cell) != Registers.cellBytes(Held.A))
      continue;
    Copies.emplace_back(Left.Cell, Held.A);
  }
}

bool ParameterReads::isCopy(Value V, unsigned &Position) const {
  if (Copies.empty())
    return false;
  // What the block the function starts with is entered with there is the
  // copy only where a path leads back to that block.
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Entry)
    return false;
  for (const auto &[Cell, Of] : Copies)
    if (Cell == N.A) {
      Position = PositionOf[Of] - 1u;
      return arrives(Cell, N.B, /*Copy=*/true);
    }
  return false;
}

void ParameterReads::findHomes() {
  if (HomesKnown)
    return;
  HomesKnown = true;
  Homes.clear();
  Holding.clear();
  Always = 0;
  if (!Body->KeepsArguments)
    return;
  const unsigned Word = Registers.AddressBytes;
  const auto Add = [&](int64_t Offset, unsigned Position) {
    if (Homes.size() == limits::kMaxArgumentHomes ||
        llvm::any_of(Homes, [&](const Home &H) {
          return H.Offset == Offset && H.Position == Position;
        }))
      return false;
    Homes.push_back({Offset, static_cast<uint8_t>(Position)});
    return true;
  };
  // The argument a stored value is, where a register still holds it.
  const auto InRegister = [&](Value V, unsigned &Position) {
    return (isArgument(V, Position) || isCopy(V, Position)) &&
           Position < kParameterFacts;
  };
  // The slots given what another one holds, and that other one.
  llvm::SmallVector<std::pair<int64_t, int64_t>, 16> Given;
  for (const uint32_t I : Body->FrameStores) {
    const Statement &S = Body->Statements[I];
    if (S.Size != Word)
      continue;
    if (unsigned Position = 0; InRegister(S.B, Position))
      Add(Values.stackOffset(S.A), Position);
    else if (const std::optional<int64_t> From = slotRead(S.B))
      Given.emplace_back(Values.stackOffset(S.A), *From);
  }
  if (Homes.empty())
    return;
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const auto &[To, From] : Given)
      for (size_t K = 0; K != Homes.size(); ++K)
        if (Homes[K].Offset == From)
          Changed |= Add(To, Homes[K].Position);
  }
  // The stores that reach into one of these slots, those of a block after
  // one another, each with a bit for every slot it does.
  struct Reaching {
    uint32_t Statement;
    uint64_t Slots;
  };
  llvm::SmallVector<Reaching, 32> Stores;
  uint64_t Once = 0, Again = 0;
  for (const uint32_t I : Body->FrameStores) {
    const Statement &S = Body->Statements[I];
    const int64_t Offset = Values.stackOffset(S.A);
    uint64_t Slots = 0;
    for (size_t K = 0; K != Homes.size(); ++K)
      if (Offset < Homes[K].Offset + int64_t(Word) &&
          Homes[K].Offset < Offset + int64_t(S.Size))
        Slots |= uint64_t(1) << K;
    if (!Slots)
      continue;
    Stores.push_back({I, Slots});
    Again |= Once & Slots;
    Once |= Slots;
  }
  // A slot of the function's own, or of the room its caller keeps for the
  // registers it passes, has nothing to read before something is stored
  // there: where one store alone reaches into it, it holds what that one
  // gives it wherever it is read. What gives another slot the argument was
  // found before it.
  const int64_t Passed = Registers.StackArgumentsAtEntry;
  for (size_t K = 0; K != Homes.size(); ++K) {
    const uint64_t Bit = uint64_t(1) << K;
    const Home &H = Homes[K];
    if ((Again & Bit) || (H.Offset >= 0 && (!Registers.CallerHomesArguments ||
                                            H.Offset < int64_t(Word) ||
                                            H.Offset + int64_t(Word) > Passed)))
      continue;
    const auto Only = llvm::find_if(
        Stores, [&](const Reaching &Store) { return Store.Slots & Bit; });
    const Value Stored = Body->Statements[Only->Statement].B;
    unsigned Position = 0;
    if ((InRegister(Stored, Position) || isHeld(Stored, Position)) &&
        Position == H.Position)
      Always |= Bit;
  }
  if (Always == Once)
    return;
  // Whether the value \p S stores in the slot of \p H, whole, is the
  // argument kept there: the argument itself, what a slot that can hold it is
  // read as, or what this slot held with other values added or taken.
  const auto Keeps = [&](const Statement &S, const Home &H) {
    if (S.Size != Word || Values.stackOffset(S.A) != H.Offset)
      return false;
    if (unsigned Position = 0; InRegister(S.B, Position))
      return Position == H.Position;
    const auto Holds = [&](Value V, bool Here) {
      const std::optional<int64_t> From = slotRead(V);
      const uint32_t Order = Values.node(V).B;
      if (!From || Order >= Holding.size())
        return false;
      const uint64_t Held = Always | Holding[Order];
      for (size_t K = 0; K != Homes.size(); ++K)
        if (Homes[K].Offset == *From && Homes[K].Position == H.Position &&
            (!Here || Homes[K].Offset == H.Offset) && ((Held >> K) & 1))
          return true;
      return false;
    };
    if (Holds(S.B, /*Here=*/false))
      return true;
    // The block that gives the slot the argument and moves it there stores
    // the sum: it knows what the slot holds without a read of it.
    return isMoved(S.B, [&](Value V) {
      unsigned Position = 0;
      return Holds(V, /*Here=*/true) ||
             (InRegister(V, Position) && Position == H.Position);
    });
  };
  uint32_t Orders = 0;
  for (uint32_t Id : Graph->Order)
    Orders = std::max(Orders, Body->Blocks[Id].OrderOut);
  Holding.assign(size_t(Orders) + 1, 0);
  // Forward, to a fixed point: a bit is only ever added. The blocks are read
  // again only for one that leaves a block before it in the order what that
  // one was not entered with. The orders of a block follow one another, and
  // each says what the stores before it left; one it goes on with from its
  // one predecessor says what that one left.
  struct State {
    uint64_t In = 0;
    uint64_t Out = 0;
    uint32_t First = 0;
    uint32_t Count = 0;
  };
  llvm::SmallVector<State, 64> States(Graph->Blocks.size());
  for (size_t I = 0; I != Stores.size(); ++I)
    if (State &Own = States[Body->Statements[Stores[I].Statement].Block];
        !Own.Count++)
      Own.First = static_cast<uint32_t>(I);
  for (bool Grown = true; Grown;) {
    Grown = false;
    for (uint32_t Id : Graph->Order) {
      const Block &At = Graph->Blocks[Id];
      State &Own = States[Id];
      uint64_t Now = 0;
      for (uint32_t Pred : Graph->preds(At))
        Now |= States[Pred].Out;
      Own.In = Now;
      uint32_t Order = Body->Blocks[Id].FirstOrder;
      const auto UpTo = [&](uint32_t Last) {
        for (; Order <= Last; ++Order)
          Holding[Order] |= Now;
      };
      for (const Reaching &Store :
           llvm::ArrayRef(Stores).slice(Own.First, Own.Count)) {
        const Statement &S = Body->Statements[Store.Statement];
        UpTo(S.Order);
        uint64_t Kept = 0;
        for (uint64_t Left = Store.Slots; Left; Left &= Left - 1)
          if (const unsigned K = llvm::countr_zero(Left); Keeps(S, Homes[K]))
            Kept |= uint64_t(1) << K;
        Now = (Now & ~Store.Slots) | Kept;
      }
      UpTo(Body->Blocks[Id].OrderOut);
      const bool Grows = (Now & ~Own.Out) != 0;
      Own.Out |= Now;
      if (Grows && !Graph->Topological)
        Graph->forEachSuccessor(At, [&](uint32_t To) {
          Grown |= Graph->Blocks[To].OrderIndex <= At.OrderIndex &&
                   (Own.Out & ~States[To].In) != 0;
        });
    }
  }
}

std::optional<int64_t> ParameterReads::slotRead(Value V) const {
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Load || N.Aux != 0 ||
      N.Size != Registers.AddressBytes || !Values.isStack(N.A))
    return std::nullopt;
  return Values.stackOffset(N.A);
}

bool ParameterReads::isMoved(Value V,
                             llvm::function_ref<bool(Value)> Is) const {
  for (unsigned Looked = 0; Looked != limits::kMaxAddressTerms; ++Looked) {
    const ValueNode &N = Values.node(V);
    if (N.Kind != ValueKind::Operation || N.B == NoValue ||
        (N.Opcode != NdOp::INT_ADD && N.Opcode != NdOp::INT_SUB))
      return false;
    if (Is(N.A) || (N.Opcode == NdOp::INT_ADD && Is(N.B)))
      return true;
    V = N.A;
  }
  return false;
}

bool ParameterReads::isHeld(Value V, unsigned &Position) const {
  if (Homes.empty())
    return false;
  const std::optional<int64_t> Offset = slotRead(V);
  if (!Offset)
    return false;
  const uint32_t Order = Values.node(V).B;
  const uint64_t Held =
      Always | (Order < Holding.size() ? Holding[Order] : uint64_t(0));
  if (!Held)
    return false;
  bool Found = false;
  for (size_t K = 0; K != Homes.size(); ++K) {
    if (Homes[K].Offset != *Offset || !((Held >> K) & 1))
      continue;
    if (Found)
      return false;
    Found = true;
    Position = Homes[K].Position;
  }
  return Found;
}

bool ParameterReads::addsHeld(Value Address) const {
  if (Homes.empty())
    return false;
  // Most addresses are one value, or a number of bytes from it.
  for (;; Address = Values.node(Address).A) {
    const ValueNode &N = Values.node(Address);
    if (unsigned Position = 0; N.Kind == ValueKind::Load)
      return isHeld(Address, Position);
    if (N.Kind != ValueKind::Operation || N.Opcode != NdOp::INT_ADD ||
        N.B == NoValue)
      return false;
    if (!Values.isConstant(N.B))
      break;
  }
  llvm::SmallVector<Value, 8> Terms{Address};
  for (unsigned Looked = 0; !Terms.empty(); ++Looked) {
    if (Looked == limits::kMaxAddressTerms)
      return true;
    const Value V = Terms.pop_back_val();
    if (unsigned Position = 0; isHeld(V, Position))
      return true;
    if (const ValueNode &N = Values.node(V); N.Kind == ValueKind::Operation &&
                                             N.Opcode == NdOp::INT_ADD &&
                                             N.B != NoValue) {
      Terms.push_back(N.A);
      Terms.push_back(N.B);
    }
  }
  return false;
}

bool ParameterReads::assigns(uint32_t Cell) const {
  const uint32_t Results[3] = {Registers.IntegerResult,
                               Registers.IntegerResultHigh,
                               Registers.FloatResult};
  for (uint32_t Id : Graph->Order) {
    if (!Flow->liveOut(Id, Cell))
      continue;
    const BlockBody &B = Body->Blocks[Id];
    for (unsigned K = 0; K < 3; ++K)
      if (Results[K] == Cell && B.ResultOf[K] != NoStatement)
        return true;
    for (const CellValue &Left : Body->outs(B))
      if (Left.Cell == Cell)
        if (const ValueNode &Held = Values.node(Left.V);
            Held.Kind != ValueKind::Entry || Held.A != Cell || Held.B != Id)
          return true;
  }
  return false;
}

bool ParameterReads::reassigns(uint32_t Cell) const {
  const unsigned Index = Flow->indexOf(Cell);
  if (Index >= 64)
    return assigns(Cell);
  const uint32_t Results[3] = {Registers.IntegerResult,
                               Registers.IntegerResultHigh,
                               Registers.FloatResult};
  for (uint32_t Id : Graph->Order) {
    if (!Flow->liveOut(Id, Cell))
      continue;
    if ((Flow->reassigns(Id) >> Index) & 1)
      return true;
    const BlockBody &B = Body->Blocks[Id];
    for (unsigned K = 0; K < 3; ++K)
      if (Results[K] == Cell && B.ResultOf[K] != NoStatement)
        return true;
  }
  return false;
}

void ParameterReads::widths(
    llvm::ArrayRef<uint8_t> LeftOut, llvm::ArrayRef<uint8_t> Floats,
    std::vector<uint8_t> &Bytes,
    llvm::SmallVectorImpl<std::pair<va_t, bool>> *Narrowed,
    llvm::SmallVectorImpl<ParameterPass> *Passes, uint8_t *OnlyPassed) {
  Bytes.assign(Registers.CellCount, 0);
  if (OnlyPassed)
    *OnlyPassed = 0;
  if (Graph->Entry == NoBlock)
    return;
  const unsigned Integers = Registers.IntegerArguments.size();
  if (Passes)
    findHomes();
  // Only an argument register the function is entered with a value in,
  // and something reads the low bytes of, can be a narrower parameter. The
  // values record each such read, and a destination that reads the low
  // bytes of a register passed on to it whole reads them here: most
  // functions end with neither. Open counts the registers still taken for
  // narrower, and OpenMask has the bit the flow gave each.
  unsigned Open = 0;
  uint64_t OpenMask = 0;
  bool Any = false;
  const auto Opens = [&](uint32_t Cell) {
    const unsigned Index = Flow->indexOf(Cell);
    if (Index >= 64 || ((OpenMask >> Index) & 1) ||
        !llvm::is_contained(Registers.IntegerArguments, Cell) ||
        (Cell < Floats.size() && Floats[Cell]) ||
        !Flow->liveIn(Graph->Entry, Cell))
      return false;
    if (!Any)
      ReadWhole.assign(Registers.CellCount, 1);
    Any = true;
    ReadWhole[Cell] = 0;
    OpenMask |= uint64_t(1) << Index;
    ++Open;
    return true;
  };
  for (Value Whole : Values.lowEntryReads())
    Opens(Values.node(Whole).A);
  // The registers something reads the low bytes of: the others that are
  // looked at below are read whole by whatever reads them.
  uint64_t LowMask = OpenMask;
  // The positions a transfer's text lists, or, while the first pass is
  // under way, the ones it may pass.
  const auto Lists = [&](const Statement &S) {
    return Settled ? Flow->listed(S) : Flow->passed(S);
  };
  // The positions whose register is passed on whole to a destination with
  // no facts, and of those the ones nothing reads where the function
  // starts.
  uint8_t Passed = 0, Unread = 0;
  // With the facts settled, a register the function passes on is one it
  // is entered with a value in: where it is entered with none, no transfer
  // is looked at.
  const bool MayPass =
      Passes || llvm::any_of(Registers.IntegerArguments, [&](uint32_t Cell) {
        return Flow->liveIn(Graph->Entry, Cell);
      });
  if (Flow->facts() && MayPass)
    for (uint32_t I : Transfers) {
      const Statement &S = Body->Statements[I];
      const llvm::ArrayRef<Value> Operands = Body->operands(S);
      const CalleeFacts *Callee = nullptr;
      bool Asked = false;
      uint16_t Listed = 0;
      for (unsigned K = 0;
           K < Integers && K < kParameterFacts && K < Operands.size(); ++K) {
        unsigned From = 0;
        if (!isArgument(Operands[K], From, /*Variable=*/true)) {
          // An argument kept in another register, or in the frame, and passed
          // on from there was read whole to be kept; where it is passed on
          // to still says what it is.
          if (Passes &&
              (isCopy(Operands[K], From) || isHeld(Operands[K], From)) &&
              From < kParameterFacts && !destination(S))
            Passes->push_back({S.Target, S.ThroughSlot,
                               static_cast<uint8_t>(From),
                               static_cast<uint8_t>(K)});
          continue;
        }
        if (!Asked) {
          Asked = true;
          if ((Callee = destination(S)))
            Listed = Lists(S);
        }
        const uint32_t Cell = Registers.IntegerArguments[From];
        if (Callee) {
          if (((Listed >> K) & 1) && Callee->Parameters[K].bytes()) {
            Opens(Cell);
            if (const unsigned Index = Flow->indexOf(Cell); Index < 64)
              LowMask |= OpenMask & (uint64_t(1) << Index);
            if (Narrowed &&
                (Narrowed->empty() ||
                 Narrowed->back() != std::pair(S.Target, S.ThroughSlot)))
              Narrowed->push_back({S.Target, S.ThroughSlot});
          }
        } else if (Passes && From < kParameterFacts) {
          // Passed on whole to a destination still to come, whatever it
          // turns out to take; whether anything else reads the register
          // is still to be seen.
          unsigned Same = 0;
          Passes->push_back(
              {S.Target, S.ThroughSlot, static_cast<uint8_t>(From),
               static_cast<uint8_t>(K), isArgument(Operands[K], Same)});
          if ((Passed >> From) & 1)
            continue;
          Passed |= static_cast<uint8_t>(1u << From);
          if (!Flow->liveIn(Graph->Entry, Cell))
            Unread |= static_cast<uint8_t>(1u << From);
          else
            Opens(Cell);
        }
      }
    }
  // One still taken for narrower with no read of its low bytes is read by
  // nothing but the destinations it is passed on to.
  const auto OnlyPasses = [&] {
    if (!OnlyPassed)
      return;
    *OnlyPassed = Unread;
    for (unsigned P = 0; P < Integers && P < kParameterFacts; ++P)
      if (const uint32_t Cell = Registers.IntegerArguments[P];
          ((Passed >> P) & 1) && Any && !ReadWhole[Cell] && Bytes[Cell] == 0)
        *OnlyPassed |= static_cast<uint8_t>(1u << P);
  };
  if (!Open) {
    OnlyPasses();
    return;
  }
  const auto Close = [&](uint32_t Cell) {
    ReadWhole[Cell] = 1;
    OpenMask &= ~(uint64_t(1) << Flow->indexOf(Cell));
    --Open;
  };
  // What the text can show of those registers: the values its statements
  // read and the cells its blocks leave for later ones are made of, as far
  // as they read one. Each is marked with how it is read: whole, or only as
  // the low one, two or four bytes of it. The flow knows the registers each
  // value and each block's statements read, so nothing else is walked; what
  // a landing pad starts with is a read of none there, as it is none here.
  // A register nothing reads the low bytes of needs no marks: whatever
  // reads it reads it whole.
  enum : uint8_t { Whole = 1 };
  if (LowMask)
    Shown.assign(Values.size(), 0);
  Value Top = 0;
  const auto Read = [&](Value X) {
    const uint64_t Leaves = Flow->leaves(X) & OpenMask;
    if (!Leaves)
      return;
    if (Leaves & ~LowMask)
      for (uint32_t Cell : Registers.IntegerArguments)
        if (const unsigned Index = Flow->indexOf(Cell);
            Index < 64 && ((Leaves & ~LowMask) >> Index) & 1)
          Close(Cell);
    if (!(Leaves & LowMask))
      return;
    Shown[X] |= Whole;
    Top = std::max(Top, X);
    // What a statement reads of such a register as it found it ends the
    // search for it here.
    if (const ValueNode &N = Values.node(X);
        N.Kind == ValueKind::Entry && !ReadWhole[N.A])
      Close(N.A);
  };
  for (uint32_t Id : Graph->Order) {
    if (!Open)
      break;
    const BlockBody &B = Body->Blocks[Id];
    if (Flow->reads(Id) & OpenMask)
      for (uint32_t I = B.FirstStatement;
           I != B.FirstStatement + B.StatementCount; ++I) {
        if (I < LeftOut.size() && LeftOut[I])
          continue;
        const Statement &S = Body->Statements[I];
        if (isTransfer(S)) {
          // A transfer names what its callee takes of the registers and
          // words set for it, which is asked only where one of them reads
          // such a register.
          uint64_t Reads = Flow->leaves(S.A);
          for (Value X : Body->operands(S))
            Reads |= Flow->leaves(X);
          if (!(Reads & OpenMask))
            continue;
          if (const CalleeFacts *Callee = destination(S)) {
            // The destination reads of a register passed on whole what
            // its facts say.
            Flow->forEachPassed(
                *Body, S,
                [&](Value X, unsigned Position) {
                  if (Position < Integers && Position < kParameterFacts) {
                    const unsigned Low = Callee->Parameters[Position].bytes();
                    const ValueNode &N = Values.node(X);
                    // The registers are wider than any low bytes a fact
                    // names.
                    if (Low && N.Kind == ValueKind::Entry && !ReadWhole[N.A] &&
                        ((LowMask >> Flow->indexOf(N.A)) & 1)) {
                      Shown[X] |= static_cast<uint8_t>(Low << 1);
                      Top = std::max(Top, X);
                      return;
                    }
                  }
                  Read(X);
                },
                /*Written=*/Settled);
            Flow->forEachUnplaced(*Body, S, Read);
            continue;
          }
          if (S.A == NoValue && !Settled) {
            // What it passes on whole to a destination still to come is
            // no read here: it was listed above, and the destination will
            // say what is read of it.
            Flow->forEachPassed(
                *Body, S,
                [&](Value X, unsigned Position) {
                  unsigned From = 0;
                  if (Position < Integers && Position < kParameterFacts &&
                      isArgument(X, From, /*Variable=*/true))
                    return;
                  Read(X);
                },
                /*Written=*/false);
            Flow->forEachUnplaced(*Body, S, Read);
            continue;
          }
        }
        Flow->forEachUse(*Body, S, Read, /*Written=*/Settled);
      }
    for (const CellValue &Left : Body->outs(B)) {
      if (!Flow->liveOut(Id, Left.Cell))
        continue;
      if (const ValueNode &Held = Values.node(Left.V);
          Held.Kind == ValueKind::Entry && Held.A == Left.Cell && Held.B == Id)
        continue;
      Read(Left.V);
    }
  }
  // Nodes are made after their operands, so one pass back from the last
  // one marked marks every value a shown one is made of before it comes
  // to it.
  const auto Mark = [&](Value X) {
    if (Flow->leaves(X) & OpenMask & LowMask)
      Shown[X] |= Whole;
  };
  if (LowMask & OpenMask)
    for (Value V = Top + 1; V-- > 1 && (OpenMask & LowMask);) {
      const uint8_t Marks = Shown[V];
      if (!Marks)
        continue;
      const ValueNode &N = Values.node(V);
      switch (N.Kind) {
      case ValueKind::Entry:
        if (ReadWhole[N.A])
          break;
        if (Marks & Whole)
          Close(N.A);
        else
          // The widest of the low reads: their marks are twice their
          // bytes.
          Bytes[N.A] =
              std::max<uint8_t>(Bytes[N.A], llvm::bit_floor(Marks) >> 1);
        break;
      case ValueKind::Operation:
        // The low bytes of a value are a read of those bytes of it.
        if (N.Opcode == NdOp::SUBBYTES &&
            (N.Size == 1 || N.Size == 2 || N.Size == 4) &&
            Values.asConstant(N.B) == std::optional<uint64_t>(0)) {
          if (Flow->leaves(N.A) & OpenMask & LowMask)
            Shown[N.A] |= static_cast<uint8_t>(N.Size << 1);
          break;
        }
        Mark(N.A);
        Mark(N.B);
        Mark(N.C);
        break;
      case ValueKind::Load:
        Mark(N.A);
        break;
      case ValueKind::Piece:
        Mark(N.A);
        Mark(N.B);
        break;
      default:
        break;
      }
    }
  // An integer argument register read only so, at one, two or four bytes
  // of more, is a parameter of that width.
  for (uint32_t Cell : Registers.IntegerArguments)
    if (Cell < Bytes.size() &&
        (ReadWhole[Cell] || Bytes[Cell] >= Registers.cellBytes(Cell)))
      Bytes[Cell] = 0;
  OnlyPasses();
}

uint64_t ParameterReads::places(const Candidate &W, bool &Unplaced) const {
  uint64_t Mask = 0;
  const auto Place = [&](uint32_t Cell) {
    const unsigned Index = Flow->indexOf(Cell);
    Unplaced |= Index >= 64;
    if (Index < 64)
      Mask |= uint64_t(1) << Index;
  };
  // A slot of the function's own is in no register.
  if (W.Cell == NoCell)
    return Mask;
  Place(W.Cell);
  for (const auto &[Cell, Of] : Copies)
    if (Of == W.Cell)
      Place(Cell);
  return Mask;
}

void ParameterReads::accesses(llvm::ArrayRef<Candidate> Candidates,
                              std::vector<std::pair<Value, uint8_t>> &Out) {
  Out.clear();
  findHomes();
  uint64_t Mask = 0;
  bool Unplaced = false;
  for (const Candidate &W : Candidates)
    Mask |= places(W, Unplaced);
  if (Unplaced)
    Mask = ~uint64_t(0);
  const auto Reads = [&](Value Address) {
    return (Flow->leaves(Address) & Mask) != 0 || addsHeld(Address);
  };
  // The stores first: they are few, and where no read is made from one of
  // the registers either, the values are not walked.
  for (const Statement &S : Body->Statements)
    if (S.Kind == StatementKind::Store && S.Space == 0 &&
        !Values.isStack(S.A) && Reads(S.A))
      Out.emplace_back(S.A, S.Size);
  if (!(Flow->loadLeaves() & Mask) && Homes.empty())
    return;
  for (const Value V : Values.loads())
    if (const ValueNode &N = Values.node(V);
        N.Aux == 0 && !Values.isStack(N.A) && Reads(N.A))
      Out.emplace_back(N.A, N.Size);
}

void ParameterReads::slots(llvm::MutableArrayRef<Candidate> Slots,
                           llvm::ArrayRef<std::pair<Value, uint8_t>> Accesses,
                           llvm::ArrayRef<uint32_t> Stores,
                           llvm::ArrayRef<uint8_t> LeftOut) const {
  if (Slots.empty())
    return;
  enum : uint8_t {
    Byte = ParameterFact::ReadsByte,
    Other = ParameterFact::ReadsOther,
    Based = ParameterFact::IsBase,
    Indexed = ParameterFact::IsIndex,
  };
  // The values stored whole in a slot, which the text reads as the slot
  // where they are read after the store. Slots and stores are few: a list
  // is looked through faster than a table.
  const auto Home = [&](int64_t Offset) -> Candidate * {
    for (Candidate &W : Slots)
      if (W.Home == Offset)
        return &W;
    return nullptr;
  };
  const auto Image = [&](Value V) {
    const ValueNode &N = Values.node(V);
    return N.Kind == ValueKind::Constant &&
           (N.Aux != ValueGraph::NotAddress ||
            (this->Image.containsVA(Values.constantBits(V)) &&
             !this->Image.containsVA(0)));
  };
  // A value stored in the slot is read as it wherever it is read, for it is
  // the same address there: but a number is no address, and the same
  // number counted or passed elsewhere says nothing of the slot.
  llvm::SmallVector<std::pair<Value, Candidate *>, 8> StoredIn;
  // By the low bits of a value: most are stored in none of the slots.
  uint64_t MayBeStored = 0;
  const auto Bit = [](Value V) { return uint64_t(1) << (V % 64); };
  for (const uint32_t I : Stores)
    if (const Statement &S = Body->Statements[I];
        !(I < LeftOut.size() && LeftOut[I]) &&
        (!Values.isConstant(S.B) || Image(S.B)))
      if (Candidate *W = Home(Values.stackOffset(S.A))) {
        StoredIn.emplace_back(S.B, W);
        MayBeStored |= Bit(S.B);
      }
  // The slot whose variable the text names \p V as: a read of the slot,
  // or a value stored in it.
  const auto SlotOf = [&](Value V) -> Candidate * {
    const ValueNode &N = Values.node(V);
    if (N.Kind == ValueKind::Load)
      return N.Aux == 0 && N.Size == Registers.AddressBytes &&
                     Values.isStack(N.A)
                 ? Home(Values.stackOffset(N.A))
                 : nullptr;
    if (MayBeStored & Bit(V))
      for (const auto &[Stored, W] : StoredIn)
        if (Stored == V)
          return W;
    return nullptr;
  };
  // Memory read or written at a slot's variable, a number of bytes from it,
  // or a variable number of elements from it, is what it points to; added
  // to an address of the image it is an index into what lies there.
  for (const auto &[Address, Size] : Accesses) {
    Candidate *W = SlotOf(Address);
    if (const ValueNode &Sum = Values.node(Address);
        !W && Sum.Kind == ValueKind::Operation && Sum.Opcode == NdOp::INT_ADD &&
        Sum.B != NoValue) {
      Candidate *Left = SlotOf(Sum.A), *Right = SlotOf(Sum.B);
      if ((Left != nullptr) == (Right != nullptr))
        continue;
      W = Left ? Left : Right;
      const Value Beside = Left ? Sum.B : Sum.A;
      if (Image(Beside)) {
        W->Seen |= Indexed;
        continue;
      }
      if (Values.isConstant(Beside) && Values.node(Beside).Size <= 8) {
        const int64_t Number = Values.signedConstant(Beside);
        if (Number >= int64_t(limits::kMaxRecordOffset) ||
            Number <= -int64_t(limits::kMaxRecordOffset)) {
          W->Seen |= Indexed;
          continue;
        }
        W->Seen |= Based;
      } else if (const ValueNode &Index = Values.node(Beside);
                 !Values.isConstant(Beside) &&
                 !(Index.Kind == ValueKind::Operation &&
                   (Index.Opcode == NdOp::INT_SEXT ||
                    Index.Opcode == NdOp::INT_ZEXT ||
                    Index.Opcode == NdOp::INT_MULT ||
                    Index.Opcode == NdOp::INT_LEFT))) {
        // Added to another value as wide as an address, either may be the
        // address the other indexes; added to a narrower number widened,
        // or to one scaled, the slot's variable is the address.
        continue;
      }
    } else if (W) {
      W->Seen |= Based;
    }
    if (W)
      W->Seen |= Size == 1 ? Byte : Other;
  }
  // What each destination a slot's variable is passed to does with it, as
  // the facts know it.
  if (!Flow->facts() || Registers.ArgumentsOnStack)
    return;
  const unsigned Integers = Registers.IntegerArguments.size();
  for (uint32_t I : Transfers) {
    if (I < LeftOut.size() && LeftOut[I])
      continue;
    const Statement &S = Body->Statements[I];
    const llvm::ArrayRef<Value> Operands = Body->operands(S);
    const CalleeFacts *Callee = nullptr;
    bool Asked = false;
    uint16_t Listed = 0;
    for (unsigned K = 0;
         K < Integers && K < kParameterFacts && K < Operands.size(); ++K) {
      Candidate *W = SlotOf(Operands[K]);
      if (!W)
        continue;
      if (!Asked) {
        Asked = true;
        if ((Callee = destination(S)))
          Listed = Settled ? Flow->listed(S) : Flow->passed(S);
      }
      if (!Callee)
        break;
      if ((Listed >> K) & 1)
        W->Seen |= Callee->Parameters[K].Uses;
    }
  }
}

void ParameterReads::pointers(
    llvm::MutableArrayRef<Candidate> Candidates,
    llvm::ArrayRef<std::pair<Value, uint8_t>> Accesses,
    llvm::ArrayRef<uint8_t> ValueBits, uint8_t MemoryBit,
    llvm::ArrayRef<uint8_t> LeftOut, bool Records) {
  if (Candidates.empty())
    return;
  findHomes();
  enum : uint8_t {
    Byte = ParameterFact::ReadsByte,
    Other = ParameterFact::ReadsOther,
    Based = ParameterFact::IsBase,
    Indexed = ParameterFact::IsIndex,
  };
  // Most addresses are counted from none of them, which the flow and the
  // reads of memory say at once: a value is looked into only where it
  // reads the register of one, by the bit the flow gave it, or reads
  // memory while one is kept in a slot.
  uint64_t InRegisters = 0;
  bool InSlots = false, Unplaced = false;
  // The registers one that is still looked at may be read in: its own,
  // and those the function keeps it in.
  const auto Places = [&](const Candidate &W) { return places(W, Unplaced); };
  for (const Candidate &W : Candidates) {
    InSlots |= W.Kept;
    InRegisters |= Places(W);
  }
  const auto MayName = [&](Value V) {
    if (Unplaced || (Flow->leaves(V) & InRegisters) != 0)
      return true;
    const bool Known = V < ValueBits.size();
    if (Known && !(ValueBits[V] & MemoryBit))
      return false;
    return (Known && InSlots) || addsHeld(V);
  };
  // The candidate \p V is the variable of: its register as a block was
  // entered with it, or the slot it is kept in, or another that can hold it.
  const auto Variable = [&](Value V) -> Candidate * {
    const ValueNode &N = Values.node(V);
    if (N.Kind == ValueKind::Entry) {
      if (unsigned Position = 0; isArgument(V, Position) || isCopy(V, Position))
        for (Candidate &W : Candidates)
          if (W.Cell == Registers.IntegerArguments[Position])
            return &W;
    } else if (N.Kind == ValueKind::Load && N.Aux == 0 &&
               N.Size == Registers.AddressBytes && Values.isStack(N.A)) {
      const int64_t Offset = Values.stackOffset(N.A);
      for (Candidate &W : Candidates)
        if (W.Kept && W.Home == Offset)
          return &W;
      if (unsigned Position = 0; isHeld(V, Position))
        for (Candidate &W : Candidates)
          if (W.Cell == Registers.IntegerArguments[Position])
            return &W;
    }
    return nullptr;
  };
  // Nothing more is asked of one that is no pointer to bytes once nothing
  // more can be told of it: an index is a number whatever else is read
  // through it, and so is one kept in a slot, or one of code whose
  // addresses say nothing of what holds them.
  const auto Settle = [&](Candidate &W) {
    if (!(W.Seen & Other) || (Records && !W.Kept && !(W.Seen & Indexed)))
      return;
    InRegisters &= ~Places(W);
    if (W.Kept)
      InSlots = llvm::any_of(Candidates, [](const Candidate &Each) {
        return Each.Kept && !(Each.Seen & Other);
      });
  };
  // The values memory is reached at by themselves, or a number of bytes
  // from them, found the first time one is asked for: what a variable is
  // added to in an address. A register that holds one value through the
  // function is such a value in every block where it is in one.
  bool BasesKnown = false;
  uint64_t BaseCells = 0;
  // A register holds one value through the function where at most one of
  // the blocks that lead on to another leaves a value of its own in it:
  // what the last block of a path does to it, as restoring it for the
  // caller, no block sees.
  uint64_t OnceAsked = 0, Once = 0;
  const auto WrittenOnce = [&](unsigned Index) {
    const uint64_t Bit = uint64_t(1) << Index;
    if (!(OnceAsked & Bit)) {
      OnceAsked |= Bit;
      unsigned Writers = 0;
      for (uint32_t Id : Graph->Order) {
        const Block &G = Graph->Blocks[Id];
        if ((Flow->rebinds(Id) & Bit) &&
            (G.Taken != NoBlock || G.Next != NoBlock || G.CaseCount != 0) &&
            ++Writers == 2)
          break;
      }
      if (Writers < 2)
        Once |= Bit;
    }
    return (Once & Bit) != 0;
  };
  const auto IsAddress = [&](Value Asked) {
    if (!BasesKnown) {
      BasesKnown = true;
      IsBase.assign(Values.size(), 0);
      const auto Reaches = [&](Value Address) {
        const ValueNode *N = &Values.node(Address);
        if (N->Kind == ValueKind::Operation && N->Opcode == NdOp::INT_ADD &&
            N->B != NoValue && Values.isConstant(N->B) &&
            Values.node(N->B).Aux == ValueGraph::NotAddress) {
          Address = N->A;
          N = &Values.node(Address);
        }
        if (N->Kind == ValueKind::Constant || N->Kind == ValueKind::Stack)
          return;
        IsBase[Address] = 1;
        if (N->Kind == ValueKind::Entry)
          if (const unsigned Index = Flow->indexOf(N->A); Index < 64)
            BaseCells |= uint64_t(1) << Index;
      };
      // Every access says so, of whatever variable: the list given has
      // those of the candidates only where it was made for them.
      for (const Value V : Values.loads())
        if (const ValueNode &N = Values.node(V); N.Aux == 0)
          Reaches(N.A);
      for (const Statement &S : Body->Statements)
        if (S.Kind == StatementKind::Store && S.Space == 0)
          Reaches(S.A);
    }
    if (IsBase[Asked])
      return true;
    const ValueNode &N = Values.node(Asked);
    if (N.Kind != ValueKind::Entry)
      return false;
    const unsigned Index = Flow->indexOf(N.A);
    return Index < 64 && ((BaseCells >> Index) & 1) && WrittenOnce(Index);
  };
  // Every access through an address counted from one such variable says
  // what it points to: a byte, or something else. An address that is the
  // sum of two of them, or of more terms than are looked at, says of each
  // only that it is no plain pointer to bytes.
  for (const auto &[Address, Size] : Accesses) {
    if (!MayName(Address))
      continue;
    llvm::SmallVector<Candidate *, 2> Found;
    llvm::SmallVector<Value, 8> Terms{Address};
    unsigned Looked = 0;
    // Whether everything the address adds to them is a number of bytes,
    // and whether it adds them to an address of the image: what such an
    // address is counted from is an index into what lies there.
    bool Offsets = true, Indexes = false;
    // The one other term that is no number, where there is just one.
    Value Beside = NoValue;
    for (; !Terms.empty() && Looked != limits::kMaxAddressTerms; ++Looked) {
      const Value V = Terms.pop_back_val();
      if (Candidate *W = Variable(V)) {
        Found.push_back(W);
        continue;
      }
      const ValueNode &N = Values.node(V);
      if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ADD &&
          N.B != NoValue) {
        Terms.push_back(N.A);
        Terms.push_back(N.B);
      } else if (N.Kind != ValueKind::Constant) {
        Beside = Offsets ? V : NoValue;
        Offsets = false;
      } else if (const int64_t Number =
                     N.Size <= 8 ? Values.signedConstant(V) : 0;
                 N.Aux != ValueGraph::NotAddress ||
                 (Image.containsVA(Values.constantBits(V)) &&
                  !Image.containsVA(0)) ||
                 Number >= int64_t(limits::kMaxRecordOffset) ||
                 Number <= -int64_t(limits::kMaxRecordOffset)) {
        // An address the code names as one, or a number that can only be
        // one: where the image lies at no low address, no offset into a
        // record reaches it, and none reaches as far as a device's.
        Indexes = true;
      }
    }
    // Added to a value that memory is reached at by itself, the variable
    // is the index and that value the address.
    if (Beside != NoValue && Terms.empty() && Found.size() == 1 && !Indexes &&
        IsAddress(Beside))
      Indexes = true;
    const bool Plain = Terms.empty() && Found.size() == 1 && !Indexes;
    for (Candidate *W : Found) {
      if (Indexes)
        W->Seen |= Indexed;
      // Memory at the variable itself, or a number of bytes from it, is
      // what it points to: it is the address, and nothing it is counted
      // from.
      if (Plain && Offsets)
        W->Seen |= Based;
      if (Plain && Size == 1) {
        W->Seen |= Byte;
        continue;
      }
      W->Seen |= Other;
      Settle(*W);
    }
  }
  // What each destination it is passed on to does with it, as far as the
  // facts know the destination: the routine's own declaration, for a
  // routine of the C library, and what was settled of its body for a
  // function of the image.
  if (!Flow->facts() || Registers.ArgumentsOnStack)
    return;
  const unsigned Integers = Registers.IntegerArguments.size();
  for (uint32_t I : Transfers) {
    const Statement &S = Body->Statements[I];
    // A block whose statements read none of their registers passes none
    // of those.
    if ((!InSlots && !Unplaced && Homes.empty() &&
         !(Flow->reads(S.Block) & InRegisters)) ||
        (I < LeftOut.size() && LeftOut[I]))
      continue;
    const llvm::ArrayRef<Value> Operands = Body->operands(S);
    const CalleeFacts *Callee = nullptr;
    bool Asked = false;
    uint16_t Listed = 0;
    for (unsigned K = 0;
         K < Integers && K < kParameterFacts && K < Operands.size(); ++K) {
      Candidate *W = MayName(Operands[K]) ? Variable(Operands[K]) : nullptr;
      if (!W)
        continue;
      if (!Asked) {
        Asked = true;
        if ((Callee = destination(S)))
          Listed = Settled ? Flow->listed(S) : Flow->passed(S);
      }
      if (!Callee)
        break;
      if (!((Listed >> K) & 1))
        continue;
      W->Seen |= Callee->Parameters[K].Uses;
      Settle(*W);
    }
  }
}
