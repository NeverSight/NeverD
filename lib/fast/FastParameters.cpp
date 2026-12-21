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

bool ParameterReads::isArgument(Value V, unsigned &Position) const {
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
  return true;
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
  if (Flow->facts())
    for (uint32_t I : Transfers) {
      const Statement &S = Body->Statements[I];
      const llvm::ArrayRef<Value> Operands = Body->operands(S);
      const CalleeFacts *Callee = nullptr;
      bool Asked = false;
      uint16_t Listed = 0;
      for (unsigned K = 0;
           K < Integers && K < kParameterFacts && K < Operands.size(); ++K) {
        unsigned From = 0;
        if (!isArgument(Operands[K], From))
          continue;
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
          Passes->push_back({S.Target, S.ThroughSlot,
                             static_cast<uint8_t>(From),
                             static_cast<uint8_t>(K)});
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
            Flow->forEachUse(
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
            continue;
          }
          if (S.A == NoValue && !Settled) {
            // What it passes on whole to a destination still to come is
            // no read here: it was listed above, and the destination will say
            // what is read of it.
            Flow->forEachUse(*Body, S, [&](Value X, unsigned Position) {
              unsigned From = 0;
              if (Position < Integers && Position < kParameterFacts &&
                  isArgument(X, From))
                return;
              Read(X);
            });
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

void ParameterReads::accesses(
    std::vector<std::pair<Value, uint8_t>> &Out) const {
  Out.clear();
  for (Value V = 1; V < Values.size(); ++V)
    if (const ValueNode &N = Values.node(V);
        N.Kind == ValueKind::Load && N.Aux == 0 && !Values.isStack(N.A))
      Out.emplace_back(N.A, N.Size);
  for (const Statement &S : Body->Statements)
    if (S.Kind == StatementKind::Store && S.Space == 0 && !Values.isStack(S.A))
      Out.emplace_back(S.A, S.Size);
}

void ParameterReads::pointers(
    llvm::MutableArrayRef<Candidate> Candidates,
    llvm::ArrayRef<std::pair<Value, uint8_t>> Accesses,
    llvm::ArrayRef<uint8_t> ValueBits, uint8_t MemoryBit,
    llvm::ArrayRef<uint8_t> LeftOut, bool Records) {
  if (Candidates.empty())
    return;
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
  for (const Candidate &W : Candidates) {
    const unsigned Index = Flow->indexOf(W.Cell);
    InSlots |= W.Kept;
    Unplaced |= Index >= 64;
    if (Index < 64)
      InRegisters |= uint64_t(1) << Index;
  }
  const auto MayName = [&](Value V) {
    return Unplaced || (Flow->leaves(V) & InRegisters) != 0 ||
           (InSlots && V < ValueBits.size() && (ValueBits[V] & MemoryBit));
  };
  // The candidate \p V is the variable of: its register as a block was
  // entered with it, or the slot it is kept in.
  const auto Variable = [&](Value V) -> Candidate * {
    const ValueNode &N = Values.node(V);
    if (N.Kind == ValueKind::Entry) {
      if (unsigned Position = 0; isArgument(V, Position))
        for (Candidate &W : Candidates)
          if (W.Cell == N.A)
            return &W;
    } else if (N.Kind == ValueKind::Load && N.Aux == 0 &&
               N.Size == Registers.AddressBytes && Values.isStack(N.A)) {
      const int64_t Offset = Values.stackOffset(N.A);
      for (Candidate &W : Candidates)
        if (W.Kept && W.Home == Offset)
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
    if (const unsigned Index = Flow->indexOf(W.Cell); Index < 64)
      InRegisters &= ~(uint64_t(1) << Index);
    if (W.Kept)
      InSlots = llvm::any_of(Candidates, [](const Candidate &Each) {
        return Each.Kept && !(Each.Seen & Other);
      });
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
        Offsets = false;
      } else if (N.Aux != ValueGraph::NotAddress ||
                 (Image.containsVA(Values.constantBits(V)) &&
                  !Image.containsVA(0))) {
        // An address the code names as one, or a number that can only be
        // one: where the image lies at no low address, no offset into a
        // record reaches it.
        Indexes = true;
      }
    }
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
    if ((!InSlots && !Unplaced && !(Flow->reads(S.Block) & InRegisters)) ||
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
