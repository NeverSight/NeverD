//===- FastParameters.cpp - What a function reads of its arguments --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastParameters.h"

#include "neverd/fast/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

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

bool ParameterReads::isPassedOn(
    Value V, unsigned &Position,
    llvm::SmallDenseMap<uint32_t, bool, 8> &Assigned) const {
  const bool Copied = isCopy(V, Position);
  if (!Copied && !isArgument(V, Position))
    return false;
  const uint32_t Cell = Values.node(V).A;
  const auto [Known, New] = Assigned.try_emplace(Cell);
  // The block the function starts with gives the one it is kept in the
  // argument.
  if (New)
    Known->second = assignedBeside(Cell, Copied ? Graph->Entry : NoBlock);
  return !Known->second;
}

bool ParameterReads::assignedBeside(uint32_t Cell, uint32_t Block) const {
  const uint32_t Results[3] = {Registers.IntegerResult,
                               Registers.IntegerResultHigh,
                               Registers.FloatResult};
  for (uint32_t Id : Graph->Order) {
    if (Id == Block || !Flow->liveOut(Id, Cell))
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
    llvm::SmallVectorImpl<ParameterPass> *Passes, uint8_t *OnlyPassed,
    bool IncomingOnly) {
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
  for (Value Whole : Flow->lowEntryReads())
    Opens(Values.node(Whole).A);
  // And so is one read by arithmetic something takes only the low bytes of.
  for (Value Of : Flow->lowArithmetic())
    if (const uint64_t Leaves = Flow->leaves(Of))
      for (uint32_t Cell : Registers.IntegerArguments)
        if (const unsigned Index = Flow->indexOf(Cell);
            Index < 64 && ((Leaves >> Index) & 1))
          Opens(Cell);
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
        if (!isArgument(Operands[K], From, /*Variable=*/!IncomingOnly)) {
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
    // search for it here. For a split parameter the backward walk first
    // checks whether this entry value can still be the incoming argument.
    if (const ValueNode &N = Values.node(X);
        !IncomingOnly && N.Kind == ValueKind::Entry && !ReadWhole[N.A])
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
        if (IncomingOnly) {
          unsigned Position;
          if (!isArgument(V, Position))
            break;
        }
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
        // The low bytes of a sum come of the low bytes of its terms, which C
        // computes in a type no narrower than an int.
        if (!(Marks & Whole) && ValueGraph::lowOfLow(N.Opcode)) {
          const auto Low = [&](Value X) {
            if (X != NoValue && (Flow->leaves(X) & OpenMask & LowMask))
              Shown[X] |= 4 << 1;
          };
          Low(N.A);
          if (N.Opcode == NdOp::INT_LEFT)
            Mark(N.B);
          else
            Low(N.B);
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

// Only a verified call through the matching tracepoint descriptor
// has the iterator's register ABI. Other indirect calls read whole cells.
static llvm::ArrayRef<uint8_t> traceArguments(const BinaryImage &Image,
                                              const Statement &S) {
  if (S.Kind != StatementKind::Call || S.A == NoValue || S.ThroughSlot ||
      !Image.AArch64LinuxKernel || !Image.BytePatchRanges.empty())
    return {};
  const auto &Calls = Image.AArch64LinuxKernel->TraceArguments;
  const auto It = Calls.find(S.Address);
  if (It == Calls.end())
    return {};
  return It->second;
}

// Follow the high bytes that would be lost by declaring a narrower input.
// A compiler often moves a flag in a full W register before testing its
// low bits in a successor. Within an expression, track which bits can
// still depend on the discarded bytes, including through shifts and masks.
// Keep the bit positions across edges too. Shifted copies can carry a
// discarded bit below the original byte boundary or move it above a test.
bool ParameterReads::usesOnlyLowBytes(uint32_t Cell, unsigned Bytes,
                                      bool *WiderCall) const {
  if (WiderCall)
    *WiderCall = false;
  // Without a named transfer the check is independent of other bodies.
  if ((!Settled && !Transfers.empty()) || Graph->Entry == NoBlock || !Bytes ||
      Bytes >= 8 || Graph->Blocks.size() > limits::kMaxParameterSliceWork)
    return false;
  if (!Flow->liveIn(Graph->Entry, Cell))
    return true;
  const unsigned Index = Flow->indexOf(Cell);
  if (Index >= 64)
    return false;
  const uint64_t High = ~uint64_t{0} << (8 * Bytes);
  llvm::SmallVector<uint64_t, 16> Incoming(Graph->Blocks.size(), 0);
  llvm::SmallDenseMap<std::pair<uint32_t, unsigned>, uint64_t, 8> Masks;
  llvm::SmallVector<uint32_t, 16> Work;
  Incoming[Graph->Entry] = uint64_t{1} << Index;
  Masks.try_emplace(std::make_pair(Graph->Entry, Index), High);
  Work.push_back(Graph->Entry);
  unsigned Budget = limits::kMaxParameterSliceWork;
  while (!Work.empty()) {
    const uint32_t Id = Work.pop_back_val();
    const Block &B = Graph->Blocks[Id];
    const BlockBody &Code = Body->Blocks[Id];
    if (!Budget || B.ExceptionEntry || B.CaseCount >= Budget)
      return false;
    Budget -= B.CaseCount + 1;
    const uint64_t In = Incoming[Id];
    // The call still reads its arguments from In. What it leaves in
    // those cells no longer carries the incoming bits. Account for
    // explicit definitions, including saved copies, below.
    uint64_t Out = In & ~Flow->callWrites(Id);
    std::array<uint64_t, 64> OutMasks{};
    for (uint64_t Cells = In; Cells; Cells &= Cells - 1) {
      const unsigned I = llvm::countr_zero(Cells);
      OutMasks[I] = Masks.lookup({Id, I});
    }
    bool Safe = true;
    const auto Carries = [&](auto &&Self, Value V, unsigned Depth) -> uint64_t {
      if (!Safe || !Budget || Depth > limits::kMaxParameterSliceDepth) {
        Safe = false;
        return 0;
      }
      --Budget;
      if (V == NoValue || !(Flow->leaves(V) & In))
        return 0;
      const ValueNode &N = Values.node(V);
      if (!N.Size || N.Size > 8) {
        Safe = false;
        return 0;
      }
      const uint64_t Width = llvm::maskTrailingOnes<uint64_t>(8 * N.Size);
      if (N.Kind == ValueKind::Entry) {
        const unsigned From = Flow->indexOf(N.A);
        Safe = N.B == Id && From < 64;
        return Safe ? Masks.lookup({Id, From}) & Width : 0;
      }
      if (N.Kind == ValueKind::Load) {
        // The input can affect a load only through its address. Check
        // every address bit, even if the caller keeps just one data bit.
        if (Self(Self, N.A, Depth + 1))
          Safe = false;
        return 0;
      }
      if (N.Kind != ValueKind::Operation) {
        Safe = false;
        return 0;
      }
      const uint64_t A = Self(Self, N.A, Depth + 1);
      const uint64_t R = Self(Self, N.B, Depth + 1);
      const uint64_t C = Self(Self, N.C, Depth + 1);
      if (!Safe || !(A | R | C))
        return 0;
      const uint64_t Both = A | R;
      if (!A && N.Opcode == NdOp::SELECT)
        return (R | C) & Width;
      if (!C) {
        switch (N.Opcode) {
        case NdOp::INT_AND: {
          const Value Other = A ? N.B : N.A;
          if (auto Mask = Values.asConstant(Other))
            return Both & *Mask & Width;
          // A zero-extended mask clears every bit above its source
          // width even when its low bits come from a run-time load.
          // Keep the dependency positions after any earlier shifts.
          const ValueNode &M = Values.node(Other);
          if (M.Kind == ValueKind::Operation && M.Opcode == NdOp::INT_ZEXT) {
            const unsigned Low = Values.node(M.A).Size;
            if (Low && Low < N.Size)
              return Both & llvm::maskTrailingOnes<uint64_t>(8 * Low);
          }
          return Both & Width;
        }
        case NdOp::INT_OR:
          if (auto Mask = Values.asConstant(A ? N.B : N.A))
            return Both & ~*Mask & Width;
          return Both & Width;
        case NdOp::INT_XOR:
        case NdOp::INT_NOT:
          return Both & Width;
        case NdOp::INT_ADD:
        case NdOp::INT_SUB:
        case NdOp::INT_NEG2:
        case NdOp::INT_MULT:
          // Carries and borrows travel toward more significant bits.
          // Keep every bit from the lowest possible dependency upwards.
          return (Both | -Both) & Width;
        default:
          break;
        }
      }
      if (!R && !C) {
        if (N.Opcode == NdOp::COPY || N.Opcode == NdOp::INT_ZEXT)
          return A & Width;
        const unsigned Bits = 8 * Values.node(N.A).Size;
        const auto Extend = [&] {
          const uint64_t Sign = uint64_t{1} << (Bits - 1);
          return (A & Sign) ? A | ~(Sign - 1) : A;
        };
        if (N.Opcode == NdOp::INT_SEXT)
          return Extend() & Width;
        if (auto K = Values.asConstant(N.B); K && *K < Bits) {
          if (N.Opcode == NdOp::INT_RIGHT)
            return (A >> *K) & Width;
          if (N.Opcode == NdOp::INT_LEFT)
            return (A << *K) & Width;
          if (N.Opcode == NdOp::INT_ASHR)
            return (Extend() >> *K) & Width;
          if (N.Opcode == NdOp::SUBBYTES && *K < Bits / 8)
            return (A >> (*K * 8)) & Width;
        }
      }
      Safe = false;
      return 0;
    };
    for (uint32_t I = Code.FirstStatement;
         I != Code.FirstStatement + Code.StatementCount; ++I) {
      const Statement &S = Body->Statements[I];
      if (!Budget || S.Kind == StatementKind::Gap)
        return false;
      --Budget;
      // A declared result and a declared call argument observe only
      // their low bytes. Keep the full value for a destination whose
      // inputs can still grow, and for every other use of the register.
      const auto Check = [&](Value V, unsigned Used = 0) {
        if (!Safe)
          return false;
        auto Carry = Carries(Carries, V, 0);
        if (Used && Used < sizeof(Carry))
          Carry &= llvm::maskTrailingOnes<uint64_t>(8 * Used);
        if (Carry)
          Safe = false;
        return Carry != 0;
      };
      const auto *To = Settled && isTransfer(S) && !S.ThroughSlot &&
                               S.Kind != StatementKind::ComputedJump
                           ? destination(S)
                           : nullptr;
      if (To && To->Stated && To->Declared && To->ArgumentsKnown &&
          !To->Variadic) {
        Flow->forEachUnplaced(*Body, S, Check);
        Flow->forEachPassed(
            *Body, S,
            [&](Value V, unsigned P) {
              unsigned Read = 0;
              if (P < Registers.IntegerArguments.size() &&
                  P < To->Arguments.Integers)
                Read = To->declaredBytes(
                    P, Registers.cellBytes(Registers.IntegerArguments[P]));
              if (!Check(V, Read) || !WiderCall || !Read)
                return;
              // Compare with the original argument at this register. The
              // settled shape can include bytes read by a callee even when
              // its source declaration did not mention those bytes.
              const uint32_t At =
                  Registers.cellOffset(Registers.IntegerArguments[P]);
              *WiderCall = llvm::any_of(
                  To->Stated->Arguments, [&](const StatedArgument &A) {
                    return A.In == StatedArgument::Place::IntegerRegister &&
                           A.At == At && A.Bytes && A.Bytes < Read;
                  });
            },
            /*Written=*/false);
      } else if (const auto Widths = traceArguments(Image, S);
                 !Widths.empty()) {
        Flow->forEachUnplaced(*Body, S, Check);
        Flow->forEachPassed(
            *Body, S,
            [&](Value V, unsigned P) {
              Check(V, P < Widths.size() ? Widths[P] : 0);
            },
            /*Written=*/false);
      } else {
        const unsigned Returned =
            S.Kind == StatementKind::Return && Flow->returnsInteger(S)
                ? Flow->resultBytes()
                : 0;
        Flow->forEachUse(*Body, S, [&](Value V) { Check(V, Returned); });
      }
      if (!Safe)
        return false;
    }
    for (const CellValue &Left : Body->outs(Code)) {
      if (!Budget)
        return false;
      --Budget;
      if (!Flow->liveOut(Id, Left.Cell))
        continue;
      const unsigned To = Flow->indexOf(Left.Cell);
      const uint64_t Carry = Carries(Carries, Left.V, 0);
      if (!Safe || (Carry && To >= 64))
        return false;
      if (To < 64) {
        const uint64_t Bit = uint64_t{1} << To;
        Out = Carry ? Out | Bit : Out & ~Bit;
        OutMasks[To] = Carry;
      }
    }
    Graph->forEachSuccessor(B, [&](uint32_t To) {
      bool Changed = false;
      for (uint64_t Cells = Out; Cells; Cells &= Cells - 1) {
        if (!Budget) {
          Safe = false;
          return;
        }
        --Budget;
        const unsigned I = llvm::countr_zero(Cells);
        auto &Mask = Masks[{To, I}];
        Changed |= (OutMasks[I] & ~Mask) != 0;
        Mask |= OutMasks[I];
      }
      if (Changed) {
        Incoming[To] |= Out;
        Work.push_back(To);
      }
    });
    if (!Safe)
      return false;
  }
  return true;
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

/// Reads \p V as a number of times some other value, and that value.
static std::pair<Value, uint64_t> multipleOf(const ValueGraph &Values, Value V,
                                             unsigned Depth = 0) {
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Operation || N.B == NoValue ||
      Depth == fast::limits::kMaxStrideDepth)
    return {V, 1};
  if (N.Opcode == NdOp::INT_MULT || N.Opcode == NdOp::INT_LEFT) {
    const std::optional<uint64_t> By = Values.asConstant(N.B);
    if (!By || (N.Opcode == NdOp::INT_LEFT && *By >= 64))
      return {V, 1};
    const auto [Of, Times] = multipleOf(Values, N.A, Depth + 1);
    return {Of, N.Opcode == NdOp::INT_MULT ? Times * *By : Times << *By};
  }
  if (N.Opcode == NdOp::INT_ADD || N.Opcode == NdOp::INT_SUB) {
    const auto [Left, Lefts] = multipleOf(Values, N.A, Depth + 1);
    const auto [Right, Rights] = multipleOf(Values, N.B, Depth + 1);
    if (Left == Right)
      return {Left,
              N.Opcode == NdOp::INT_ADD ? Lefts + Rights : Lefts - Rights};
  }
  return {V, 1};
}

std::optional<ElementAddress>
fast::elementAddress(const ValueGraph &Values, Value Address,
                     llvm::function_ref<unsigned(Value)> Width,
                     llvm::function_ref<bool(Value)> Opaque) {
  if (Width(Address))
    return ElementAddress{Address};
  // The terms of the sum the address is: the pointer, the bytes of the
  // elements counted, and a number of bytes.
  ElementAddress At;
  unsigned Size = 0;
  Value Scaled = NoValue;
  uint64_t Bytes = 0;
  llvm::SmallVector<Value, 4> Terms{Address};
  for (unsigned Looked = 0; !Terms.empty(); ++Looked) {
    const Value Term = Terms.pop_back_val();
    const ValueNode &N = Values.node(Term);
    if (Looked == fast::limits::kMaxAddressTerms) {
      return std::nullopt;
    } else if (const unsigned Each = Width(Term)) {
      if (At.Base != NoValue)
        return std::nullopt;
      At.Base = Term;
      Size = Each;
    } else if (Values.isConstant(Term)) {
      if (N.Size > 8 || N.Aux != ValueGraph::NotAddress)
        return std::nullopt;
      Bytes += static_cast<uint64_t>(Values.signedConstant(Term));
    } else if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ADD &&
               N.B != NoValue && !Opaque(Term)) {
      Terms.push_back(N.A);
      Terms.push_back(N.B);
    } else if (Scaled == NoValue) {
      Scaled = Term;
    } else {
      return std::nullopt;
    }
  }
  const int64_t Distance = static_cast<int64_t>(Bytes);
  if (At.Base == NoValue || Distance % int64_t(Size) != 0)
    return std::nullopt;
  At.Distance = Distance / int64_t(Size);
  if (Scaled == NoValue || Size == 1) {
    At.Index = Scaled;
    return At;
  }
  // As many bytes as so many elements take.
  const ValueNode &By = Values.node(Scaled);
  if (By.Kind != ValueKind::Operation || By.B == NoValue || Opaque(Scaled))
    return std::nullopt;
  const std::optional<uint64_t> Factor = Values.asConstant(By.B);
  if (!Factor ||
      !(By.Opcode == NdOp::INT_MULT ? *Factor == Size
        : By.Opcode == NdOp::INT_LEFT
            ? llvm::isPowerOf2_32(Size) && *Factor == llvm::Log2_32(Size)
            : false))
    return std::nullopt;
  At.Index = By.A;
  return At;
}

void ParameterReads::addElement(Candidate &W, const MemoryAccess &Access,
                                Value Read) {
  if (W.Element == Candidate::Unlike)
    return;
  std::optional<ElementAddress> At;
  if (Access.Size > 1)
    At = elementAddress(
        Values, Access.Address,
        [&](Value V) { return V == Read ? unsigned(Access.Size) : 0u; },
        [](Value) { return false; });
  // Code may name the number of elements before those counted in the count
  // itself, as wide as an address: `(uint64_t)i + 8`.
  Value Index = At ? At->Index : NoValue;
  int64_t Distance = At ? At->Distance : 0;
  if (Index != NoValue)
    if (const ValueNode &N = Values.node(Index);
        N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ADD &&
        N.B != NoValue && Values.isConstant(N.B)) {
      Distance += Values.signedConstant(N.B);
      Index = N.A;
    }
  // Counted by a number of them at a time, the elements are records of that
  // many: `x * 3` numbers beside each other for each x.
  if (Index != NoValue && multipleOf(Values, Index).second != 1)
    At = std::nullopt;
  W.reaches(Access.Size, Access.Size == 1 || At);
  if (!At)
    return;
  // Elements that only start further on are those of an array a record holds.
  const bool Counted = Index != NoValue;
  W.Array |= Counted && Distance <= 0;
  W.Beside |= Counted ? Distance > 0 : Distance != 0;
  Elements.push_back({Access.Data, &W, Access.Written});
}

void ElementFact::add(const ElementFact &Other, unsigned AddressBytes) {
  if (Of == Unlike)
    return;
  if (Of == None || Other.Of == None) {
    const bool Further =
        (Of == None && Beside) || (Other.Of == None && Other.Beside);
    if (Of == None)
      *this = Other;
    // A word as wide as an address may be the first of several pointers, the
    // next of which code passes on in the same way.
    if (Further && (bytes() != AddressBytes || isFloating()))
      Beside = true;
    return;
  }
  if (Other.bytes() != bytes()) {
    *this = Unlike;
    return;
  }
  // Of two of one width a floating one says more.
  Of = std::max(Of, Other.Of);
  Array |= Other.Array;
  Beside |= Other.Beside;
  Strings |= Other.Strings;
  Others |= Other.Others;
  Pointers |= Other.Pointers;
}

ElementFact ParameterReads::Candidate::told(unsigned Words,
                                            unsigned AddressBytes) const {
  if (Element <= 1) {
    ElementFact At;
    At.Beside = Further;
    return At;
  }
  if (Element == Unlike)
    return ElementFact::Unlike;
  ElementFact At = Element == 2 ? ElementFact::Integer2
                   : Element == 4
                       ? Floating ? ElementFact::Float4 : ElementFact::Integer4
                   : Floating ? ElementFact::Float8
                              : ElementFact::Integer8;
  At.Array = Array;
  At.Beside = Beside || (Further && (Element != AddressBytes || Floating));
  At.Strings =
      (Words & (ParameterFact::ReadsByte | ParameterFact::IsString)) != 0;
  At.Others = (Words & ParameterFact::ReadsOther) != 0;
  At.Pointers =
      (Words & (ParameterFact::IsBase | ParameterFact::IsPointer)) != 0;
  return At;
}

void ParameterReads::Candidate::addTold(const ElementFact &Told) {
  if (Told.Of == ElementFact::None) {
    Further |= Told.Beside;
    return;
  }
  reaches(Told.bytes(), Told.Of != ElementFact::Unlike);
  Array |= Told.Array;
  Beside |= Told.Beside;
  Floating |= Told.isFloating();
  Words |= (Told.Strings ? ParameterFact::ReadsByte : 0) |
           (Told.Others ? ParameterFact::ReadsOther : 0) |
           (Told.Pointers ? ParameterFact::IsPointer : 0);
}

ParameterReads::Candidate *ParameterReads::word(Value V) const {
  if (Values.node(V).Kind != ValueKind::Load)
    return nullptr;
  const auto Known = llvm::lower_bound(
      ReadWords, V, [](const auto &Each, Value V) { return Each.first < V; });
  return Known != ReadWords.end() && Known->first == V ? Known->second
                                                       : nullptr;
}

bool ParameterReads::words(llvm::ArrayRef<Candidate> Of,
                           llvm::MutableArrayRef<Candidate> Words,
                           llvm::function_ref<bool(const Candidate &)> May,
                           llvm::function_ref<uint8_t(Value)> Uses,
                           llvm::ArrayRef<MemoryAccess> Accesses,
                           llvm::ArrayRef<uint8_t> LeftOut) {
  ReadWords.clear();
  bool Any = false;
  for (const Element &Each : Elements) {
    if (!May(*Each.Of))
      continue;
    Any = true;
    Candidate &Word = Words[Each.Of - Of.begin()];
    if (Each.Written)
      Word.Seen |= Uses(Each.Data);
    else
      ReadWords.emplace_back(Each.Data, &Word);
  }
  if (!ReadWords.empty()) {
    llvm::sort(ReadWords, llvm::less_first());
    reached(Words, [&](Value V) { return word(V); }, Accesses, LeftOut);
  }
  return Any;
}

void ParameterReads::floatingElements(llvm::MutableArrayRef<Candidate> Of) {
  const auto Asks = [](const Candidate &W) {
    return W.Element == 4 || W.Element == 8;
  };
  if (llvm::none_of(Of, Asks))
    return;
  // How the function's operations take each element they read, or make it. A
  // constant written there is one value with every other use of its number,
  // which say nothing of it.
  enum : uint8_t { AsFloat = 1, AsInteger = 2 };
  const auto IsConstant = [&](Value V) {
    return V == NoValue || Values.isConstant(V);
  };
  llvm::SmallVector<std::pair<Value, uint8_t>, 16> Data;
  for (const Element &Each : Elements)
    if (!IsConstant(Each.Data) && Asks(*Each.Of))
      Data.push_back({Each.Data, 0});
  llvm::sort(Data);
  const auto Known = [&](Value V) {
    return llvm::lower_bound(
        Data, V, [](const auto &Each, Value V) { return Each.first < V; });
  };
  // By the low bits of a value: most are none of them.
  uint64_t MayBe = 0;
  const auto Bit = [](Value V) { return uint64_t(1) << (V % 64); };
  for (const auto &[V, How] : Data)
    MayBe |= Bit(V);
  const auto Takes = [&](Value V, uint8_t How) {
    if (!(MayBe & Bit(V)))
      return;
    if (const auto At = Known(V); At != Data.end() && At->first == V)
      At->second |= How;
  };
  bool Any = false;
  const llvm::ArrayRef<ValueNode> Nodes = Values.nodes();
  for (Value V = 1; V < Nodes.size(); ++V) {
    const ValueNode &N = Nodes[V];
    if (N.Kind != ValueKind::Operation)
      continue;
    // One of constants alone, as code clears the x87 stack with, says
    // nothing.
    const uint8_t Numbers = numbersOf(N.Opcode);
    if (!Numbers || (IsConstant(N.A) && IsConstant(N.B) && IsConstant(N.C)))
      continue;
    if (Numbers & ProducesFloat)
      Takes(V, AsFloat);
    if (Numbers & (ReadsFloat | ReadsInteger)) {
      const uint8_t How = Numbers & ReadsFloat ? AsFloat : AsInteger;
      Takes(N.A, How);
      Takes(N.B, How);
      Takes(N.C, How);
    }
    Any |= (Numbers & (ProducesFloat | ReadsFloat)) != 0;
  }
  // Without such an operation none of the function's numbers is floating.
  if (!Any)
    return;
  llvm::SmallVector<const Candidate *, kParameterFacts> Integers;
  for (const Element &Each : Elements)
    if (!IsConstant(Each.Data) && Asks(*Each.Of)) {
      const uint8_t How = Known(Each.Data)->second;
      Each.Of->Floating |= (How & AsFloat) != 0;
      if (How & AsInteger)
        Integers.push_back(Each.Of);
    }
  for (Candidate &W : Of)
    if (Asks(W) && !W.Floating && !llvm::is_contained(Integers, &W))
      W.Element = Candidate::Unlike;
}

void ParameterReads::accesses(llvm::ArrayRef<Candidate> Candidates,
                              std::vector<MemoryAccess> &Out) {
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
      Out.push_back({S.A, S.B, static_cast<uint8_t>(S.Size), true});
  if (!(Flow->loadLeaves() & Mask) && Homes.empty())
    return;
  for (const Value V : Values.loads())
    if (const ValueNode &N = Values.node(V);
        N.Aux == 0 && !Values.isStack(N.A) && Reads(N.A))
      Out.push_back({N.A, V, N.Size, false});
}

const CalleeFacts *ParameterReads::calledFor(Value V) const {
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Result || N.B != 0 || N.A >= Body->Statements.size())
    return nullptr;
  const Statement &S = Body->Statements[N.A];
  return S.Kind == StatementKind::Call ? destination(S) : nullptr;
}

std::array<uint8_t, kParameterFacts>
ParameterReads::formatUses(const Statement &S,
                           const CalleeFacts &Callee) const {
  std::array<uint8_t, kParameterFacts> Uses{};
  if (!S.FormatIntegers)
    return Uses;
  const std::optional<FormatArguments> Named =
      passedFormat(Image, Values, *Body, *Flow->facts(), Registers,
                   Body->operands(S)[Callee.Format - 1]);
  if (!Named || Callee.Format + Named->integers() != S.FormatIntegers)
    return Uses;
  // The integer arguments go in the registers after the format's, each in
  // the next one; the floating ones in registers of their own.
  for (unsigned I = 0, K = Callee.Format; I != Named->Count && K < Uses.size();
       ++I)
    if (!((Named->Floating >> I) & 1))
      Uses[K++] = ((Named->Strings >> I) & 1)    ? ParameterFact::IsString
                  : ((Named->Pointers >> I) & 1) ? ParameterFact::IsPointer
                                                 : 0;
  return Uses;
}

std::optional<bool> ParameterReads::countKind(Value V) const {
  const ValueNode &N = Values.node(V);
  if (N.Kind == ValueKind::Result)
    return declaredResult(V) == DeclaredResult::Number;
  if (N.Kind != ValueKind::Operation)
    return false;
  // Divided or shifted down and brought back up by the same number a value is
  // itself, rounded: an address aligned so is one still.
  const auto RoundedBy = [&](NdOp Down, NdOp SignedDown) {
    const ValueNode &Low = Values.node(N.A);
    return Low.Kind == ValueKind::Operation && Low.B == N.B &&
           Values.isConstant(N.B) &&
           (Low.Opcode == Down || Low.Opcode == SignedDown);
  };
  switch (N.Opcode) {
  case NdOp::INT_MULT:
    if (RoundedBy(NdOp::INT_DIV, NdOp::INT_SDIV))
      return std::nullopt;
    return true;
  case NdOp::INT_LEFT:
    if (RoundedBy(NdOp::INT_RIGHT, NdOp::INT_ASHR))
      return std::nullopt;
    return true;
  case NdOp::INT_SEXT:
  case NdOp::INT_ZEXT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_DIV:
  case NdOp::INT_SDIV:
  case NdOp::INT_REM:
  case NdOp::INT_SREM:
    return true;
  case NdOp::INT_AND: {
    // The low bits of a value; an address keeps its high ones.
    const std::optional<uint64_t> Mask = Values.asConstant(N.B);
    return Mask && llvm::isUInt<32>(*Mask);
  }
  default:
    return false;
  }
}

bool ParameterReads::isCount(Value V) {
  // An address can be rounded repeatedly and used at each step. For
  // these pairs alone isNumber has exactly the answer of isCount, so
  // each can keep it without treating an unscaled address as a number.
  const auto Before = [&](Value X) { return Values.node(Values.node(X).A).A; };
  Value At = V;
  std::optional<bool> Answer = countKind(At);
  while (!Answer) {
    if (const auto Known = Numbers.find(At); Known != Numbers.end()) {
      Answer = Known->second;
      break;
    }
    At = Before(At);
    Answer = countKind(At);
  }
  for (; V != At; V = Before(V))
    Numbers[V] = *Answer;
  return *Answer;
}

void ParameterReads::findFrameStores() {
  if (FrameStoresKnown)
    return;
  FrameStoresKnown = true;
  FrameStores.clear();
  AddressedSlots.clear();
  WidestStore = 0;
  for (const uint32_t I : Body->FrameStores) {
    const Statement &S = Body->Statements[I];
    FrameStores.emplace_back(Values.stackOffset(S.A), I);
    WidestStore = std::max<unsigned>(WidestStore, S.Size);
  }
  for (const Statement &S : Body->Statements) {
    if (S.Kind == StatementKind::Store && S.Space == 0 && Values.isStack(S.B))
      AddressedSlots.push_back(Values.stackOffset(S.B));
    for (const Value V : Body->operands(S))
      if (Values.isStack(V))
        AddressedSlots.push_back(Values.stackOffset(V));
  }
  llvm::sort(FrameStores);
  llvm::sort(AddressedSlots);
}

bool ParameterReads::countsDown(
    uint32_t Id, Value Moved, llvm::function_ref<bool(Value, uint32_t)> Reads,
    llvm::function_ref<bool(uint32_t)> Keeps) const {
  const ValueNode &N = Values.node(Moved);
  if (N.Kind != ValueKind::Operation || N.Opcode != NdOp::INT_ADD ||
      N.B == NoValue || !Values.isConstant(N.B) ||
      Values.signedConstant(N.B) >= 0 || !Reads(N.A, Id))
    return false;
  // Whether the branch that ends a block asks for zero in the variable, or in
  // what the block moved it to, which reads as the number it was moved by.
  const auto Asks = [&](uint32_t At) {
    const llvm::ArrayRef<Statement> Ending = Body->statements(Body->Blocks[At]);
    if (Ending.empty() || Ending.back().Kind != StatementKind::Branch)
      return false;
    const ValueNode &Test = Values.node(Ending.back().A);
    if (Test.Kind != ValueKind::Operation ||
        (Test.Opcode != NdOp::INT_EQUAL && Test.Opcode != NdOp::INT_NOTEQUAL) ||
        Values.node(Test.B).Size > 8 || !Values.isConstant(Test.B))
      return false;
    const int64_t Against = Values.signedConstant(Test.B);
    return (Against == 0 && Reads(Test.A, At)) ||
           (At == Id &&
            ((Against == 0 && Test.A == Moved) ||
             (Against == -Values.signedConstant(N.B) && Test.A == N.A)));
  };
  // Where what it was moved to goes on to, nearest first.
  llvm::SmallVector<uint32_t, 16> Reached;
  llvm::BitVector Seen(Graph->Blocks.size());
  const auto Follow = [&](uint32_t From) {
    Graph->forEachSuccessor(Graph->Blocks[From], [&](uint32_t To) {
      if (!Seen[To]) {
        Seen.set(To);
        Reached.push_back(To);
      }
    });
  };
  bool Asked = Asks(Id);
  Follow(Id);
  for (size_t K = 0; K != Reached.size() &&
                     K != limits::kMaxNumberDefinitions && !(Asked && Seen[Id]);
       ++K) {
    Asked |= Asks(Reached[K]);
    if (Keeps(Reached[K]))
      Follow(Reached[K]);
  }
  return Asked && Seen[Id];
}

bool ParameterReads::isNumber(Value Asked) {
  if (isCount(Asked))
    return true;
  if (const auto [Known, New] = Numbers.try_emplace(Asked, false); !New)
    return Known->second;
  const auto Plain = [&](Value V) {
    return Values.isConstant(V) &&
           Values.node(V).Aux == ValueGraph::NotAddress &&
           (!Image.containsVA(Values.constantBits(V)) || Image.containsVA(0));
  };
  // The values still to be looked at, and the variables met: a register where
  // a block starts, and a slot of the frame. One met again adds nothing: it
  // is a number where its other definitions are.
  llvm::SmallVector<Value, 16> Work{Asked};
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 16> Cells;
  llvm::SmallVector<int64_t, 4> Slots;
  const auto Meet = [](auto &Met, const auto &Variable) {
    if (!llvm::is_contained(Met, Variable))
      Met.push_back(Variable);
  };
  // Whether one is given a number, whether one is moved by a number, and
  // whether every definition met says what it gives.
  bool Starts = false, Moves = false, Every = true;
  // Whether a loop moves one down until it is zero, as no pointer is.
  bool Down = false;
  unsigned Looked = 0;
  size_t NextCell = 0, NextSlot = 0;
  while (!Work.empty() || NextCell != Cells.size() ||
         NextSlot != Slots.size()) {
    if (++Looked > limits::kMaxNumberDefinitions) {
      Every = false;
      break;
    }
    if (!Work.empty()) {
      const Value V = Work.pop_back_val();
      const ValueNode &N = Values.node(V);
      if (N.Kind == ValueKind::Constant) {
        if (Plain(V))
          Starts = true;
        else
          Every = false;
      } else if (N.Kind == ValueKind::Entry) {
        Meet(Cells, std::pair(N.A, N.B));
      } else if (const std::optional<int64_t> Offset = slotRead(V)) {
        Meet(Slots, *Offset);
      } else if (N.Kind == ValueKind::Operation && N.B != NoValue &&
                 (N.Opcode == NdOp::INT_ADD || N.Opcode == NdOp::INT_SUB)) {
        // Moved by a number it is what it was.
        Work.push_back(N.A);
        if (Plain(N.B))
          Moves = true;
        else
          Work.push_back(N.B);
      } else if (!isCount(V)) {
        Every = false;
      }
    } else if (NextCell != Cells.size()) {
      const auto [Cell, Id] = Cells[NextCell++];
      const unsigned Index = Flow->indexOf(Cell);
      // Where the function starts its caller gave it too.
      if (Id == Graph->Entry)
        Every = false;
      if (Index >= 64) {
        Every = false;
        continue;
      }
      for (const uint32_t Pred : Graph->preds(Graph->Blocks[Id])) {
        ++Looked;
        const llvm::ArrayRef<CellValue> Outs = Body->outs(Body->Blocks[Pred]);
        const auto *Left =
            llvm::find_if(Outs, [Cell = Cell](const CellValue &Each) {
              return Each.Cell == Cell;
            });
        if (!((Flow->rebinds(Pred) >> Index) & 1)) {
          Meet(Cells, std::pair(Cell, Pred));
          if (Left == Outs.end() ||
              Values.node(Left->V).Kind != ValueKind::Operation)
            continue;
          Moves = true;
          Down = Down || countsDown(
                             Pred, Left->V,
                             [&, Cell = Cell](Value V, uint32_t At) {
                               const ValueNode &N = Values.node(V);
                               return N.Kind == ValueKind::Entry &&
                                      N.A == Cell && N.B == At;
                             },
                             [&](uint32_t At) {
                               return !((Flow->rebinds(At) >> Index) & 1);
                             });
        } else if (Left != Outs.end()) {
          Work.push_back(Left->V);
        } else {
          // What a call left there.
          Every = false;
        }
      }
    } else {
      findFrameStores();
      const int64_t Offset = Slots[NextSlot++], Word = Registers.AddressBytes;
      if (llvm::binary_search(AddressedSlots, Offset)) {
        Every = false;
        continue;
      }
      bool Stored = false;
      llvm::SmallVector<uint32_t, 4> MovedBy, Given;
      for (auto At = llvm::lower_bound(
               FrameStores, std::pair(Offset - int64_t(WidestStore), 0u));
           At != FrameStores.end() && At->first < Offset + Word; ++At) {
        ++Looked;
        const Statement &S = Body->Statements[At->second];
        if (At->first + int64_t(S.Size) <= Offset)
          continue;
        Stored = true;
        if (At->first != Offset || S.Size != Word ||
            Values.node(S.B).Size != Word) {
          Every = false;
          Given.push_back(S.Block);
        } else if (isMoved(S.B,
                           [&](Value V) { return slotRead(V) == Offset; })) {
          Moves = true;
          MovedBy.push_back(At->second);
        } else {
          Work.push_back(S.B);
          Given.push_back(S.Block);
        }
      }
      Every &= Stored;
      // A read of the slot in a block is one of what it holds there: values
      // are the same only under one memory order.
      const auto Reads = [&](Value V, uint32_t At) {
        const uint32_t Order = Values.node(V).B;
        return slotRead(V) == Offset &&
               (Order == Body->Blocks[At].OrderOut ||
                llvm::any_of(
                    Body->statements(Body->Blocks[At]),
                    [&](const Statement &S) { return S.Order == Order; }));
      };
      for (const uint32_t I : MovedBy)
        Down =
            Down || countsDown(Body->Statements[I].Block, Body->Statements[I].B,
                               Reads, [&](uint32_t At) {
                                 return !llvm::is_contained(Given, At);
                               });
    }
  }
  // A loop's counter is one by where it starts or where it ends, whatever else
  // some other way gives it: on that one the address is a number of bytes from
  // the other.
  const bool Is = Every || (Starts && Moves) || Down;
  Numbers[Asked] = Is;
  return Is;
}

bool ParameterReads::isImageAddress(Value V) const {
  const ValueNode &N = Values.node(V);
  return N.Kind == ValueKind::Constant &&
         (N.Aux != ValueGraph::NotAddress ||
          (Image.containsVA(Values.constantBits(V)) && !Image.containsVA(0)));
}

void ParameterReads::slots(llvm::MutableArrayRef<Candidate> Slots,
                           llvm::function_ref<Candidate *(int64_t)> Home,
                           llvm::ArrayRef<MemoryAccess> Accesses,
                           llvm::ArrayRef<uint32_t> Stores,
                           llvm::ArrayRef<uint8_t> LeftOut) {
  if (Slots.empty())
    return;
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
        (!Values.isConstant(S.B) || isImageAddress(S.B)))
      if (Candidate *W = Home(Values.stackOffset(S.A))) {
        StoredIn.emplace_back(S.B, W);
        MayBeStored |= Bit(S.B);
        W->Seen |= givenResult(S.B);
        W->Record = joined(W->Record, givenRecord(S.B));
      }
  // Keep the first slot for a value stored in several. A long sequence
  // of distinct stores quickly fills the low-bit filter.
  const bool IndexStores = StoredIn.size() > limits::kMaxLinearFrameSlots;
  if (IndexStores &&
      !std::is_sorted(StoredIn.begin(), StoredIn.end(), llvm::less_first()))
    llvm::stable_sort(StoredIn, llvm::less_first());
  // The slot whose variable the text names \p V as: a read of the slot,
  // or a value stored in it, as one read from memory is.
  const auto SlotOf = [&](Value V) -> Candidate * {
    if (const ValueNode &N = Values.node(V);
        N.Kind == ValueKind::Load && N.Aux == 0 &&
        N.Size == Registers.AddressBytes && Values.isStack(N.A))
      if (Candidate *W = Home(Values.stackOffset(N.A)))
        return W;
    if (!(MayBeStored & Bit(V)))
      return nullptr;
    if (IndexStores) {
      const auto I = llvm::lower_bound(
          StoredIn, V, [](const auto &S, Value X) { return S.first < X; });
      return I != StoredIn.end() && I->first == V ? I->second : nullptr;
    }
    for (const auto &[Stored, W] : StoredIn)
      if (Stored == V)
        return W;
    return nullptr;
  };
  reached(Slots, SlotOf, Accesses, LeftOut);
}

// A recovered table gives direct evidence that its selector is an index.
// A byte load at constant + index alone cannot distinguish an image base
// from a field offset when the image also covers address zero. Only mark
// the selector itself. The address from which it was loaded may still be
// a pointer.
template <typename NamedFn>
static void markCaseIndices(const FunctionGraph &Graph,
                            const FunctionBody &Body, NamedFn Named) {
  if (Graph.Cases.empty())
    return;
  for (uint32_t Id : Graph.Order) {
    if (!Graph.Blocks[Id].CaseCount)
      continue;
    const auto Ops = Body.statements(Body.Blocks[Id]);
    if (Ops.empty())
      continue;
    const Statement &S = Ops.back();
    if (S.Kind == StatementKind::ComputedJump && S.B != NoValue &&
        (S.Jump == JumpKind::Table || S.Jump == JumpKind::Runtime))
      if (auto *W = Named(S.B))
        W->Seen |= ParameterFact::IsIndex;
  }
}

template <typename NamedFn>
void ParameterReads::reached(llvm::MutableArrayRef<Candidate> Variables,
                             NamedFn Named,
                             llvm::ArrayRef<MemoryAccess> Accesses,
                             llvm::ArrayRef<uint8_t> LeftOut) {
  enum : uint8_t {
    Byte = ParameterFact::ReadsByte,
    Other = ParameterFact::ReadsOther,
    Based = ParameterFact::IsBase,
    Indexed = ParameterFact::IsIndex,
  };
  // Memory read or written at a variable, a number of bytes from it, or a
  // variable number of elements from it, is what it points to; added to an
  // address of the image it is an index into what lies there.
  for (const MemoryAccess &Access : Accesses) {
    const Value Address = Access.Address;
    const unsigned Size = Access.Size;
    Candidate *W = Named(Address);
    // What of the address is read as the variable.
    Value Read = Address;
    // Whether the address is more than a number of bytes from it.
    bool Counted = !W;
    if (const ValueNode &Sum = Values.node(Address);
        !W && Sum.Kind == ValueKind::Operation && Sum.Opcode == NdOp::INT_ADD &&
        Sum.B != NoValue) {
      Candidate *Left = Named(Sum.A), *Right = Named(Sum.B);
      // Of two variables one that is a number counts from the other.
      if (Left && Right && isNumber(Sum.A) != isNumber(Sum.B))
        (isNumber(Sum.A) ? Left : Right) = nullptr;
      if ((Left != nullptr) == (Right != nullptr)) {
        // In a longer sum it is no more than one of the terms: what lies
        // there is an element of it, or nothing said of it is.
        llvm::SmallVector<Value, 8> Terms;
        const auto Look = [&](Value Term, Candidate *In) {
          if (In) {
            addElement(*In, Access, Term);
          } else if (const ValueNode &N = Values.node(Term);
                     N.Kind == ValueKind::Operation &&
                     N.Opcode == NdOp::INT_ADD && N.B != NoValue) {
            Terms.push_back(N.A);
            Terms.push_back(N.B);
          }
        };
        Look(Sum.A, Left);
        Look(Sum.B, Right);
        for (unsigned Looked = 2;
             !Terms.empty() && Looked != limits::kMaxAddressTerms; ++Looked) {
          const Value Term = Terms.pop_back_val();
          Look(Term, Named(Term));
        }
        continue;
      }
      W = Left ? Left : Right;
      Read = Left ? Sum.A : Sum.B;
      const Value Beside = Left ? Sum.B : Sum.A;
      if (isImageAddress(Beside)) {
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
        W->touches(Number, Size);
        Counted = false;
      } else if (!Values.isConstant(Beside)) {
        if (!isNumber(Beside))
          continue;
        W->Seen |= Based;
      }
    } else if (W) {
      W->Seen |= Based;
      W->touches(0, Size);
    }
    if (W) {
      W->Seen |= Size == 1 ? Byte : Other;
      W->Indexed |= Size == 1 && Counted;
      addElement(*W, Access, Read);
    }
  }
  markCaseIndices(*Graph, *Body, Named);
  askDestinations(Variables, Named,
                  [&](uint32_t I) { return I < LeftOut.size() && LeftOut[I]; });
}

template <typename NamedFn, typename SkippedFn>
void ParameterReads::askDestinations(llvm::MutableArrayRef<Candidate> Variables,
                                     NamedFn Named, SkippedFn Skipped) {
  llvm::SmallVector<ToldUses, 16> Told(Variables.size());
  const auto Tell = llvm::scope_exit([&] {
    for (size_t K = 0; K != Variables.size(); ++K)
      addTold(Variables[K], Told[K]);
  });
  if (!Flow->facts() || Registers.ArgumentsOnStack)
    return;
  const unsigned Integers = Registers.IntegerArguments.size();
  for (uint32_t I : Transfers) {
    if (Skipped(I))
      continue;
    const Statement &S = Body->Statements[I];
    const llvm::ArrayRef<Value> Operands = Body->operands(S);
    const CalleeFacts *Callee = nullptr;
    bool Asked = false;
    uint16_t Listed = 0;
    std::array<uint8_t, kParameterFacts> Formatted{};
    for (unsigned K = 0;
         K < Integers && K < kParameterFacts && K < Operands.size(); ++K) {
      Candidate *W = Named(Operands[K]);
      // What the destination is passed may be the address of what lies a
      // number of bytes further on.
      bool Further = false;
      if (const ValueNode &N = Values.node(Operands[K]);
          !W && N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ADD &&
          N.B != NoValue && Values.isConstant(N.B) &&
          Values.node(N.B).Aux == ValueGraph::NotAddress) {
        W = Named(N.A);
        Further = true;
      }
      if (!W)
        continue;
      if (!Asked) {
        Asked = true;
        Callee = destination(S);
        Listed = Settled ? Flow->listed(S) : Flow->passed(S);
        if (Callee)
          Formatted = formatUses(S, *Callee);
      }
      if (!((Listed >> K) & 1))
        continue;
      if (Further) {
        W->Further = true;
      } else if (Callee) {
        ToldUses &By = Told[W - Variables.begin()];
        By.Uses |= Callee->Parameters[K].Uses | Formatted[K];
        By.At.add(Callee->Parameters[K].At, Registers.AddressBytes);
        By.Record = joined(By.Record, Callee->Parameters[K].Record);
      }
    }
  }
}

void ParameterReads::pointers(llvm::MutableArrayRef<Candidate> Candidates,
                              llvm::ArrayRef<MemoryAccess> Accesses,
                              llvm::ArrayRef<uint8_t> ValueBits,
                              uint8_t MemoryBit,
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
  // The slot one is kept in may be given what a routine of the C library
  // returns.
  if (llvm::any_of(Candidates, [](const Candidate &W) { return W.Kept; }))
    for (const uint32_t I : Body->FrameStores)
      if (const Statement &S = Body->Statements[I];
          S.Size == Registers.AddressBytes)
        if (calledFor(S.B))
          for (Candidate &W : Candidates)
            if (W.Kept && W.Home == Values.stackOffset(S.A)) {
              W.Seen |= givenResult(S.B);
              W.Record = joined(W.Record, givenRecord(S.B));
            }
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
  // addresses say nothing of what holds them. But every access has a say in
  // the width of what lies there.
  const auto Undecided = [&](const Candidate &W) {
    return !(W.Seen & Other) ||
           (!(W.Seen & Indexed) && W.Element != Candidate::Unlike);
  };
  const auto Settle = [&](Candidate &W) {
    if (Undecided(W) || (Records && !W.Kept && !(W.Seen & Indexed)))
      return;
    InRegisters &= ~Places(W);
    W.Dropped = true;
    if (W.Kept)
      InSlots = llvm::any_of(Candidates, [&](const Candidate &Each) {
        return Each.Kept && Undecided(Each);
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
  // what it points to: a byte, or something else. More than a byte at the
  // sum of two of them, or anything at one of more terms than are looked at,
  // says of each only that it is no plain pointer to bytes.
  for (const MemoryAccess &Access : Accesses) {
    const Value Address = Access.Address;
    const unsigned Size = Access.Size;
    if (!MayName(Address))
      continue;
    llvm::SmallVector<Candidate *, 2> Found;
    llvm::SmallVector<Value, 2> ReadAs;
    llvm::SmallVector<Value, 8> Terms{Address};
    unsigned Looked = 0;
    // Whether everything the address adds to them is a number of bytes,
    // and whether it adds them to an address of the image: what such an
    // address is counted from is an index into what lies there.
    bool Offsets = true, Indexes = false;
    // The one other term that is no number, where there is just one, and
    // the sum of those that are.
    Value Beside = NoValue;
    int64_t Distance = 0;
    for (; !Terms.empty() && Looked != limits::kMaxAddressTerms; ++Looked) {
      const Value V = Terms.pop_back_val();
      if (Candidate *W = Variable(V)) {
        Found.push_back(W);
        ReadAs.push_back(V);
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
      } else {
        Distance += Number;
      }
    }
    // Of two of them one that is a number counts from the other.
    if (Found.size() == 2 && Found[0] != Found[1] && Terms.empty() && Offsets &&
        !Indexes)
      if (const bool First = isNumber(ReadAs[0]);
          First != isNumber(ReadAs[1])) {
        Beside = ReadAs[First ? 0 : 1];
        Found.erase(Found.begin() + (First ? 0 : 1));
        ReadAs.erase(ReadAs.begin() + (First ? 0 : 1));
        Offsets = false;
      }
    const bool Counted = Beside != NoValue && Terms.empty() &&
                         Found.size() == 1 && !Indexes && isNumber(Beside);
    // Added to a value that memory is reached at by itself, the variable
    // is the index and that value the address.
    if (Beside != NoValue && Terms.empty() && Found.size() == 1 && !Indexes &&
        !Counted && IsAddress(Beside))
      Indexes = true;
    // A byte at the sum of two values as wide as an address lies at one, as
    // many bytes on as the other says, and nothing here tells which is which:
    // it speaks neither for a pointer to bytes nor against one.
    if (Size == 1 && Terms.empty() && !Indexes &&
        (Found.size() == 2 ? Found[0] != Found[1]
                           : Beside != NoValue && !Counted))
      continue;
    const bool Plain = Terms.empty() && Found.size() == 1 && !Indexes;
    for (const auto &[W, Read] : llvm::zip_equal(Found, ReadAs)) {
      if (Indexes)
        W->Seen |= Indexed;
      // Memory at the variable itself, or a number of bytes from it, is
      // what it points to: it is the address, and nothing it is counted
      // from. So it is where all that is added to it is a number.
      if (Plain && (Offsets || Counted))
        W->Seen |= Based;
      if (Plain && Offsets) {
        W->touches(Distance, Size);
        W->DirectAccess |= Size > 1;
      }
      addElement(*W, Access, Read);
      // In front of what it points to lies nothing of that, as the header an
      // allocator keeps there: it is a pointer, to nothing told.
      if (Records && Plain && Offsets && Distance < 0) {
        W->Seen |= ParameterFact::IsPointer;
        continue;
      }
      if (Plain && Size == 1) {
        W->Seen |= Byte;
        W->Indexed |= !Offsets;
        continue;
      }
      W->Seen |= Other;
      Settle(*W);
    }
  }
  // How far one that is no longer looked at is reached through is asked of
  // every access all the same.
  if (llvm::any_of(Candidates, [](const Candidate &W) { return W.Dropped; }))
    for (const MemoryAccess &Access : Accesses) {
      Value At = Access.Address;
      int64_t Distance = 0;
      if (const ValueNode &N = Values.node(At);
          N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ADD &&
          N.B != NoValue && Values.isConstant(N.B) &&
          Values.node(N.B).Aux == ValueGraph::NotAddress) {
        Distance = Values.signedConstant(N.B);
        At = N.A;
      }
      if (Candidate *W = Variable(At); W && W->Dropped)
        W->touches(Distance, Access.Size);
    }
  markCaseIndices(*Graph, *Body, Variable);
  // A block whose statements read none of their registers passes none of
  // those.
  askDestinations(
      Candidates, [&](Value V) { return MayName(V) ? Variable(V) : nullptr; },
      [&](uint32_t I) {
        return (!InSlots && !Unplaced && Homes.empty() &&
                !(Flow->reads(Body->Statements[I].Block) & InRegisters)) ||
               (I < LeftOut.size() && LeftOut[I]);
      });
}
