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

#include "PowerPC/FastPowerPCLinkage.h"

#include "neverd/fast/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>

using namespace neverd;
using namespace neverd::fast;

unsigned FunctionFlow::trackNew(uint32_t Cell) {
  uint8_t &Index = CellIndex[Cell];
  if (Tracked.size() < 64) {
    Index = static_cast<uint8_t>(Tracked.size());
    Tracked.push_back(Cell);
  } else {
    Index = Untracked;
    WideIndex[Cell] = static_cast<uint16_t>(Overflowed.size());
    Overflowed.push_back(Cell);
  }
  return Index;
}

const CalleeFacts *FunctionFlow::calleeOf(const Statement &S) const {
  return Facts && S.A == NoValue ? Facts->find(S.Target, S.ThroughSlot)
                                 : nullptr;
}

ArgumentShape FunctionFlow::arguments(const Statement &S) const {
  return arguments(S, calleeOf(S));
}

ArgumentShape FunctionFlow::arguments(const Statement &S,
                                      const CalleeFacts *Callee) const {
  if (stackProbeBytes(S) != NoValue)
    return {};
  // A callee whose parameters are known takes those; a variadic one takes
  // at least the ones it names.
  ArgumentShape Shape;
  bool Later = false;
  // The address of a result: a callee whose body was read says whether it
  // takes one. Of any other, a register the block set for the call and
  // nothing else read is passed; one whose facts are still to come reads
  // whatever the block set.
  bool AddressKnown = false;
  if (Facts && S.A == NoValue && !Callee)
    Later = later(S);
  if (Callee && Callee->ResultAddressKnown)
    AddressKnown = true;
  const bool Address = AddressKnown ? Callee->Arguments.ResultAddress
                       : Later      ? (S.ResultAddress & AddressWritten) != 0
                                    : (S.ResultAddress & AddressUnread) != 0;
  // A format of a printf-family routine names what the call passes.
  if (Callee && Callee->ArgumentsKnown && Callee->Variadic &&
      S.FormatIntegers) {
    Shape.Integers =
        std::min<unsigned>(S.FormatIntegers, Registers.IntegerArguments.size());
    Shape.Floats =
        std::min<unsigned>(S.FormatFloats, Registers.positionalFloats());
    Shape.ResultAddress = Address;
    sharedArgumentPositions(Registers, Shape);
    return Shape;
  }
  if (Callee && Callee->ArgumentsKnown) {
    Shape = Callee->Arguments;
    // A proven register stack input is passed independently of vector
    // arguments. Leave any unused vector positions between them empty.
    if (Registers.hasStackInputSlot() && !S.MissingStackInput &&
        !S.ThroughSlot && Facts->StackInputs.contains(S.Target)) {
      const unsigned Top = Registers.positionalFloats();
      Shape.FloatSkipped |=
          static_cast<uint8_t>(((1u << Top) - 1) & ~((1u << Shape.Floats) - 1));
      Shape.Floats = Top + 1;
    }
    Shape.ResultAddress = Address;
    if (!Callee->Variadic) {
      sharedArgumentPositions(Registers, Shape);
      return Shape;
    }
  }
  Shape.ResultAddress = Address;
  // Where the convention passes arguments on the stack, a register
  // carries one only to a function of the image whose own code reads it:
  // nothing else is passed one, whatever the block left in a register.
  if (Registers.ArgumentsOnStack && !Later) {
    sharedArgumentPositions(Registers, Shape);
    return Shape;
  }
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
  const unsigned Floats = Registers.positionalFloats();
  const uint16_t Set =
      S.ArgumentsWritten | (S.ArgumentsInherited & SetIn[S.Block]);
  // The positions forwarded() numbers, as the snapshot numbers them.
  const auto Numbered = [&](uint16_t Mask) {
    return static_cast<uint16_t>((Mask & 0xff) | ((Mask >> 8) << Integers));
  };
  const uint16_t Left = Numbered(leftAlone(S));
  const uint16_t Passed = Left & Numbered(MayBePassed);
  const uint16_t Holds = Set | Left;
  if (Registers.SharesArgumentPositions && !Later) {
    countPositions(S, Passed, Shape);
    return Shape;
  }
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
  // A transfer through a pointer is also passed the leading cells that
  // every path to its block set since the last call and nothing read
  // since: what compilers put there for the call before branching to it.
  const uint16_t Carried =
      S.A != NoValue && S.Block < UnreadIn.size()
          ? S.ArgumentsInherited & S.ArgumentsUntouched & UnreadIn[S.Block]
          : 0;
  auto Count = [&](unsigned First, unsigned Cells) -> unsigned {
    // How many cells from cell \p From on \p Mask has without a gap.
    const auto Run = [&](uint16_t Mask, unsigned From = 0) -> unsigned {
      return llvm::countr_one((uint32_t(Mask) >> (First + From)) &
                              lowWords(Cells - From));
    };
    const unsigned Leading = Run(S.ArgumentsWritten);
    if (Later)
      return Leading;
    const unsigned Ahead = Run(S.ArgumentsUnread | Carried);
    unsigned Held = Run(Holds);
    while (First == 0 && Held < Cells && Padding(Held)) {
      ++Held;
      Held += Run(Holds, Held);
    }
    const unsigned Proven = llvm::bit_width(
        (uint32_t(S.ArgumentsUnread) >> First) & lowWords(Held));
    return std::max({Leading, Proven, Ahead});
  };
  // What only holds what a caller happened to leave is no argument.
  const auto LeftOut = [&](unsigned First, unsigned From, unsigned To) {
    return static_cast<uint8_t>((uint32_t(Left & ~Passed & ~Set) >> First) &
                                lowWords(To) & ~lowWords(From));
  };
  const unsigned IntegersNamed = Shape.Integers, FloatsNamed = Shape.Floats;
  Shape.Integers = std::max(Shape.Integers, Count(0, Integers));
  Shape.Floats = std::max(Shape.Floats, Count(Integers, Floats));
  if (!Later) {
    if (passesItsObject(S))
      Shape.Integers = std::max(Shape.Integers, 1u);
    if (S.A != NoValue && !Callee && Shape.Integers == 1 && Image &&
        usesCellPPUDescriptors(*Image) && Analyzing &&
        &S >= Analyzing->Statements.data() &&
        &S < Analyzing->Statements.data() + Analyzing->Statements.size() &&
        cellPPUForwardsPair(Values, Registers.IntegerArguments, S.A,
                            Analyzing->operands(S)))
      Shape.Integers = 2;
    Shape.Skipped |= LeftOut(0, IntegersNamed, Shape.Integers);
    Shape.FloatSkipped |= LeftOut(Integers, FloatsNamed, Shape.Floats);
    for (unsigned I = 1; I < Shape.Integers; I += 2)
      if (Padding(I))
        Shape.Skipped |= uint8_t(1) << I;
  }
  sharedArgumentPositions(Registers, Shape);
  return Shape;
}

bool FunctionFlow::passesItsObject(const Statement &S) const {
  if (S.A == NoValue || Registers.IntegerArguments.empty() ||
      S.OperandCount == 0 || !Analyzing || &S < Analyzing->Statements.data() ||
      &S >= Analyzing->Statements.data() + Analyzing->Statements.size())
    return false;
  // What an address wide value was read from.
  const auto ReadFrom = [&](Value V) {
    const ValueNode &N = Values.node(V);
    return N.Kind == ValueKind::Load && N.Size == Registers.AddressBytes
               ? N.A
               : NoValue;
  };
  Value Table = ReadFrom(S.A);
  if (Table == NoValue)
    return false;
  if (const ValueNode &N = Values.node(Table);
      N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ADD &&
      N.B != NoValue && Values.isConstant(N.B))
    Table = N.A;
  const Value Object = ReadFrom(Table);
  return Object != NoValue && Object == Analyzing->operands(S)[0];
}

void FunctionFlow::countPositions(const Statement &S, uint16_t Passed,
                                  ArgumentShape &Shape) const {
  const unsigned Integers = Registers.IntegerArguments.size();
  const unsigned Positions =
      std::min({Integers, Registers.positionalFloats(), 8u});
  // The cells of a mask by position, of each kind.
  struct ByPosition {
    uint32_t Integer, Floating;
    uint32_t either() const { return Integer | Floating; }
  };
  const auto Split = [&](unsigned Mask) {
    return ByPosition{Mask & lowWords(Positions),
                      (Mask >> Integers) & lowWords(Positions)};
  };
  // What was set since the last call, by this block or on every way to it.
  const ArgumentHistory &Here = S.SinceCall;
  const ArgumentHistory Since =
      S.AfterCall ? Here : Here.after(HistoryIn[S.Block]);
  const unsigned Unread = Since.Set & ~(Since.Used | Since.Tested);
  const ByPosition Own = Split(Passed & ~Since.Set),
                   Fresh = Split(Unread & Here.Set),
                   Ready = Split(Unread & ~Here.Set),
                   Again = Split(Since.Used & Here.Set),
                   Tested = Split(Since.Set & Since.Tested & ~Since.Used &
                                  ~Here.Set),
                   Used = Split(Since.Set & Since.Used & ~Here.Set),
                   Holds = Split(Since.Set | Passed);
  const bool Object = passesItsObject(S);
  // What the block set and nothing read is there for the call, and the
  // convention fills the positions in order: every one before it is passed,
  // if with nothing in it, as an empty object is. The next one is passed as
  // well where it was set on every way to the block and read by nothing;
  // where what the block set was read too, as a value both kept and passed;
  // or where a comparison is all that read it, as a compiler tests a value it
  // is about to pass. A register whose value was put to use before the block
  // was mostly set for that use.
  const unsigned Named = std::max(Shape.Integers, Shape.Floats);
  unsigned Count = std::max(Named, unsigned(Object));
  for (unsigned P = 0; P < Positions; ++P) {
    const uint32_t Bit = uint32_t(1) << P;
    const bool Next =
        (Again.Integer | Ready.either() |
         (P < limits::kTestedArgumentPositions ? Tested.Integer : 0) |
         (P == 0 ? Own.Integer : 0)) &
        Bit;
    if ((Fresh.either() & Bit) || (P == Count && Next))
      Count = std::max(Count, P + 1);
  }
  uint32_t Integer = lowWords(Shape.Integers) & ~uint32_t(Shape.Skipped);
  uint32_t Floating =
      lowWords(Shape.Floats) & ~uint32_t(floatingSkips(Registers, Shape));
  // Which of its two registers has the argument.
  for (unsigned P = Named; P < Count; ++P) {
    const uint32_t Bit = uint32_t(1) << P;
    if (!(Holds.either() & Bit))
      continue;
    bool Float;
    if ((P == 0 && Object) || (Fresh.Integer & Bit))
      Float = false;
    else if (Fresh.Floating & Bit)
      Float = true;
    else if (Ready.either() & Bit)
      Float = !(Ready.Integer & Bit);
    else if (Holds.Integer & ~Used.Integer & Bit)
      Float = false;
    else
      Float = (Own.Floating & Bit) || !(Used.Integer & Bit);
    (Float ? Floating : Integer) |= Bit;
  }
  Shape.Integers = llvm::bit_width(Integer);
  Shape.Skipped = static_cast<uint8_t>(~Integer & lowWords(Shape.Integers));
  Shape.Floats = llvm::bit_width(Floating);
  Shape.FloatSkipped = static_cast<uint8_t>(~Floating & lowWords(Shape.Floats));
}

bool FunctionFlow::moved(Value V, uint32_t Cell, uint32_t Id,
                         uint64_t Bit) const {
  // As many terms of the sum as of one an address is.
  for (unsigned Looked = 0; Looked != limits::kMaxAddressTerms; ++Looked) {
    const ValueNode &N = Values.node(V);
    if (N.Kind == ValueKind::Entry)
      return N.A == Cell && N.B == Id;
    if (N.Kind != ValueKind::Operation || N.B == NoValue ||
        (N.Opcode != NdOp::INT_ADD && N.Opcode != NdOp::INT_SUB))
      return false;
    // The one side that reads the cell is where it is a term; taken from
    // something, or on both sides, it is none.
    const bool InA = (Leaves[N.A] & Bit) != 0;
    const bool InB = (Leaves[N.B] & Bit) != 0;
    if (InA == InB || (InB && N.Opcode == NdOp::INT_SUB))
      return false;
    // Added to an address of the image it was an index into what lies
    // there, and the sum is that address.
    if (const Value Other = InA ? N.B : N.A;
        Values.isConstant(Other) &&
        (Values.node(Other).Aux != ValueGraph::NotAddress ||
         (Image && Image->containsVA(Values.constantBits(Other)) &&
          !Image->containsVA(0))))
      return false;
    V = InA ? N.A : N.B;
  }
  return false;
}

uint8_t FunctionFlow::unusedKernelArguments(const Statement &S) const {
  if (!Facts || Facts->UnusedKernelArguments.empty() || S.A != NoValue ||
      S.ThroughSlot || CallerEntry == InvalidVA)
    return 0;
  const auto Unused =
      Facts->UnusedKernelArguments.lookup({CallerEntry, S.Target});
  if (!Unused)
    return 0;
  // A call can clobber x1 before a later call whose second argument
  // is unused. Keep an explicit assignment, even at such a call.
  const unsigned Inherited = SetOut.empty()
                                 ? S.ArgumentsInherited
                                 : S.ArgumentsInherited & SetOut[S.Block];
  const unsigned Lost = (1u << 1) & ~(S.ArgumentsWritten | Inherited);
  // The caller's prototype can exclude precisely the incoming register
  // being checked. Test whether the bits survived, before that filter.
  return static_cast<uint8_t>(Unused & (leftAlone(S) | Lost));
}

uint16_t FunctionFlow::listed(const Statement &S) const {
  return listed(S, calleeOf(S));
}

uint16_t FunctionFlow::listed(const Statement &S,
                              const CalleeFacts *Callee) const {
  const ArgumentShape Shape = arguments(S, Callee);
  return static_cast<uint16_t>(
      (((1u << Shape.Integers) - 1) &
       ~unsigned(Shape.Skipped | unusedKernelArguments(S))) |
      ((((1u << Shape.Floats) - 1) & ~unsigned(Shape.FloatSkipped))
       << Registers.IntegerArguments.size()));
}

uint16_t FunctionFlow::passed(const Statement &S) const {
  if (stackProbeBytes(S) != NoValue)
    return 0;
  const uint16_t Set =
      S.ArgumentsWritten | (S.ArgumentsInherited & SetIn[S.Block]);
  // Nothing is known of such a function yet.
  if (later(S))
    return Set;
  const CalleeFacts *Callee = calleeOf(S);
  const uint16_t Counted = listed(S, Callee);
  // A callee with known parameters reads those and no more, and so does a
  // printf-family routine whose format names its further ones.
  return Callee && Callee->ArgumentsKnown &&
                 (!Callee->Variadic || S.FormatIntegers)
             ? Counted
             : Counted | Set;
}

bool FunctionFlow::forwardsResultAddress(const Statement &S) const {
  // As forwarded(): neither the block nor any path to it wrote the cell.
  if (!(S.ResultAddress & AddressInherited) || leftByChance(S))
    return false;
  const uint8_t Index = CellIndex[Registers.ResultAddress];
  return Index == Unread ||
         (Index != Untracked && !((WrittenIn[S.Block] >> Index) & 1));
}

ArgumentShape FunctionFlow::parameters(const FunctionGraph &Graph) const {
  ArgumentShape Shape;
  if (Graph.Entry == NoBlock)
    return Shape;
  // A cell the masks have a bit for, at a position laterFrom() numbers,
  // is read while the facts of later functions are to come only as
  // deferLaterReads() found.
  const auto Reads = [&](uint32_t Cell, unsigned Bit) {
    if (Deferred && Bit <= 16 && CellIndex[Cell] < 64)
      return ((OwnReads >> Bit) & 1) != 0;
    return liveIn(Graph.Entry, Cell);
  };
  const auto Position = [](unsigned I, unsigned First) {
    return I < 8 ? First + I : 32u;
  };
  Shape.ResultAddress = Registers.ResultAddress != UINT32_MAX &&
                        Reads(Registers.ResultAddress, 16);
  for (unsigned I = 0; I < Registers.IntegerArguments.size(); ++I)
    if (Reads(Registers.IntegerArguments[I], Position(I, 0)))
      Shape.Integers = I + 1;
  // The padding before an argument of two registers the function names:
  // an odd cell it does not read, below one it does.
  if (Registers.PadsNamedArgumentPairs)
    for (unsigned I = 1; I + 1 < Shape.Integers; I += 2)
      if (!Reads(Registers.IntegerArguments[I], Position(I, 0)) &&
          Reads(Registers.IntegerArguments[I + 1], Position(I + 1, 0)))
        Shape.Skipped |= uint8_t(1) << I;
  // Where the registers are not filled in order, every one below the
  // last it reads that it does not read is one it is not passed.
  if (Registers.TakesAnyArgumentRegister)
    for (unsigned I = 0; I + 1 < Shape.Integers && I < 8; ++I)
      if (!Reads(Registers.IntegerArguments[I], Position(I, 0)))
        Shape.Skipped |= uint8_t(1) << I;
  for (unsigned I = 0; I < Registers.positionalFloats(); ++I)
    if (Reads(Registers.FloatArguments[I], Position(I, 8)))
      Shape.Floats = I + 1;
  // Where each position has one register, the one it reads is the argument
  // there: an integer cell below the last it reads that it does not read is
  // not passed where it reads the floating cell of that position.
  if (Registers.SharesArgumentPositions)
    for (unsigned I = 0; I + 1 < Shape.Integers && I < Shape.Floats && I < 8;
         ++I)
      if (!Reads(Registers.IntegerArguments[I], Position(I, 0)) &&
          Reads(Registers.FloatArguments[I], Position(I, 8)))
        Shape.Skipped |= uint8_t(1) << I;
  sharedArgumentPositions(Registers, Shape);
  return Shape;
}

bool fast::refineArguments(const RegisterModel &Registers, ArgumentShape &Told,
                           ArgumentShape Reads) {
  // Where the function takes the floating register of a position, an integer
  // one its text reads there is one it only passes on.
  if (const uint8_t Floats = floatingPositions(Registers, Told)) {
    Reads.Skipped |= Floats & lowWords(std::min(Reads.Integers, 8u));
    Reads.FloatSkipped &= static_cast<uint8_t>(~Floats);
    Reads.Floats = std::max<unsigned>(Reads.Floats, llvm::bit_width(Floats));
  }
  ArgumentShape Refined = Told;
  Refined.Integers = std::max(Told.Integers, Reads.Integers);
  Refined.Floats = std::max(Told.Floats, Reads.Floats);
  Refined.ResultAddress |= Reads.ResultAddress;
  // A cell its callers leave out as padding stays left out only while the
  // text does not read it, and so does the floating cell of a position an
  // integer argument takes.
  Refined.Skipped =
      leftOutStill(Told.Skipped, Told.Integers, Reads.Skipped, Reads.Integers);
  Refined.FloatSkipped = leftOutStill(Told.FloatSkipped, Told.Floats,
                                      Reads.FloatSkipped, Reads.Floats);
  sharedArgumentPositions(Registers, Refined);
  if (Refined.Integers == Told.Integers && Refined.Floats == Told.Floats &&
      Refined.ResultAddress == Told.ResultAddress &&
      Refined.Skipped == Told.Skipped &&
      Refined.FloatSkipped == Told.FloatSkipped)
    return false;
  Told = Refined;
  return true;
}

uint8_t FunctionFlow::readsItself(const FunctionGraph &Graph,
                                  llvm::ArrayRef<uint32_t> Cells,
                                  unsigned First) const {
  uint8_t Mask = 0;
  if (Graph.Entry == NoBlock)
    return Mask;
  for (unsigned I = 0; I < Cells.size() && I < 8; ++I) {
    const bool Read = Deferred && CellIndex[Cells[I]] < 64
                          ? ((OwnReads >> (First + I)) & 1) != 0
                          : liveIn(Graph.Entry, Cells[I]);
    if (Read)
      Mask |= static_cast<uint8_t>(1u << I);
  }
  return Mask;
}

uint8_t FunctionFlow::integerReads(const FunctionGraph &Graph) const {
  return readsItself(Graph, Registers.IntegerArguments, 0);
}

uint8_t FunctionFlow::floatReads(const FunctionGraph &Graph) const {
  return readsItself(Graph,
                     llvm::ArrayRef(Registers.FloatArguments)
                         .take_front(Registers.positionalFloats()),
                     8);
}

bool FunctionFlow::later(const Statement &S) const {
  if (!Facts || !Facts->Later || !S.isNamedTransfer() || S.ThroughSlot)
    return false;
  // Asked of a statement of the body analyzed: as analyze() found.
  if (LaterBody && &S >= LaterBody->Statements.data() &&
      &S < LaterBody->Statements.data() + LaterBody->Statements.size())
    return LaterStatement[&S - LaterBody->Statements.data()];
  return !Facts->find(S.Target, false) && Facts->Later(S.Target);
}

template <typename VisitT>
void FunctionFlow::forEachArgumentCell(VisitT Visit) const {
  const auto Argument = [&](uint32_t Cell, uint32_t Bit) {
    if (Cell != UINT32_MAX)
      Visit(Bit, Cell);
  };
  for (unsigned I = 0; I < Registers.IntegerArguments.size() && I < 8; ++I)
    Argument(Registers.IntegerArguments[I], I);
  for (unsigned I = 0; I < Registers.positionalFloats() && I < 8; ++I)
    Argument(Registers.FloatArguments[I], 8 + I);
  Argument(Registers.ResultAddress, 16);
}

template <typename VisitT>
void FunctionFlow::forEachArgument(VisitT Visit) const {
  forEachArgumentCell([&](uint32_t Bit, uint32_t Cell) {
    if (const uint8_t Index = CellIndex[Cell]; Index < 64)
      Visit(Bit, uint32_t(Index));
  });
}

uint32_t FunctionFlow::laterFrom(const FunctionBody &Body, const Statement &S,
                                 unsigned Position) const {
  const size_t K = HeldArguments.size();
  const llvm::ArrayRef<Value> Operands = Body.operands(S);
  if (!Deferred || Held.empty() || Position >= Operands.size())
    return 0;
  // Only what the function does not read itself: the rest it takes
  // anyway.
  const uint64_t Leaf = Leaves[Operands[Position]];
  uint32_t From = 0;
  for (size_t A = 0; A < K; ++A)
    if (Leaf & Held[S.Block * K + A])
      From |= uint32_t(1) << HeldArguments[A].first;
  return From & ~OwnReads;
}

uint32_t FunctionFlow::argumentsMoved(Value V, uint64_t Kept) const {
  uint32_t From = 0;
  for (uint64_t Cells = movedCell(V) & Kept; Cells; Cells &= Cells - 1)
    From |= uint32_t(1) << ArgumentOf[Tracked[llvm::countr_zero(Cells)]];
  return From;
}

// Visit every reachable block once in flow order. A changed output
// invalidates only the blocks that use it. Repeat only for edges back
// to a block already visited, including a block's edge to itself.
template <bool Forward, typename Transfer>
static void propagate(const FunctionGraph &Graph, Transfer Update) {
  const auto InOrder = [&](auto &Visit) {
    if constexpr (Forward) {
      for (uint32_t Id : Graph.Order)
        Visit(Id);
    } else {
      for (uint32_t Id : llvm::reverse(Graph.Order))
        Visit(Id);
    }
  };
  if (Graph.Topological) {
    InOrder(Update);
    return;
  }
  llvm::SmallVector<uint8_t> Pending(Graph.Blocks.size(), 1);
  for (bool Again = true; Again;) {
    Again = false;
    auto Visit = [&](uint32_t Id) {
      if (!Pending[Id])
        return;
      Pending[Id] = 0;
      if (!Update(Id))
        return;
      const Block &B = Graph.Blocks[Id];
      auto Schedule = [&](uint32_t Other) {
        Pending[Other] = 1;
        const uint32_t At = Graph.Blocks[Other].OrderIndex;
        Again |= At != NoBlock &&
                 (Forward ? At <= B.OrderIndex : At >= B.OrderIndex);
      };
      if constexpr (Forward)
        Graph.forEachSuccessor(B, Schedule);
      else
        for (uint32_t Pred : Graph.preds(B))
          Schedule(Pred);
    };
    InOrder(Visit);
  }
}

void FunctionFlow::deferLaterReads(const FunctionGraph &Graph,
                                   const FunctionBody &Body) {
  Deferred = Facts && Facts->Later;
  HeldArguments.clear();
  Held.clear();
  OwnReads = 0;
  LeftCells = 0;
  if (!Deferred || EntryBlock == NoBlock)
    return;
  findOwnReads(Graph, Body);
  // What the function reads itself its callers are told in any case.
  forEachArgument([&](uint32_t Bit, uint32_t Index) {
    if (!((OwnReads >> Bit) & 1))
      LeftCells |= uint64_t(1) << Index;
  });
}

void FunctionFlow::findOwnReads(const FunctionGraph &Graph,
                                const FunctionBody &Body) {
  // The argument cells the function reads as passed, counting what it
  // passes later functions: nothing else can be read of what it was
  // passed.
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 17> Live;
  forEachArgument([&](uint32_t Bit, uint32_t Index) {
    if ((LiveIn[EntryBlock] >> Index) & 1)
      Live.push_back({Bit, Index});
  });
  if (Live.empty())
    return;
  const auto EndsUnknown = [&](uint32_t Id) {
    const llvm::ArrayRef<Statement> Statements =
        Body.statements(Body.Blocks[Id]);
    return !Statements.empty() && Statements.back().hasUnknownSuccessor();
  };
  // What a block reads of a cell no path to it changed is what the
  // function was passed in it: most read every argument so.
  uint64_t Direct = 0;
  for (uint32_t Id : Graph.Order) {
    Direct |= ReadsNow[Id] & ~ChangedIn[Id];
    if (EndsUnknown(Id))
      Direct |= ~ChangedOut[Id];
  }
  const auto ReadsItself = [&](unsigned Index) {
    return !((ArgumentsForLater >> Index) & 1);
  };
  for (const auto &[Bit, Index] : Live)
    if (((Direct >> Index) & 1) && ReadsItself(Index))
      OwnReads |= uint32_t(1) << Bit;
    else
      HeldArguments.push_back({Bit, Index});
  if (HeldArguments.empty())
    return;
  // Where nothing is passed a later function, the others are read as the
  // liveness found.
  if (llvm::none_of(Body.Statements, [&](const Statement &S) {
        return later(S) && passed(S) != 0;
      })) {
    for (const auto &[Bit, Index] : HeldArguments)
      if (ReadsItself(Index))
        OwnReads |= uint32_t(1) << Bit;
    HeldArguments.clear();
    return;
  }
  const size_t Blocks = Graph.Blocks.size();
  // The others, forward to a fixed point: a cell holds something made
  // from an argument where it passes a block unwritten, or where the
  // block's value for it is made from a cell that does. A call's results
  // are made from nothing of the function's own: what it was passed is
  // read there.
  const size_t K = HeldArguments.size();
  Held.assign(Blocks * K, 0);
  HeldOut.assign(Blocks * K, 0);
  propagate</*Forward=*/true>(Graph, [&](uint32_t Id) {
    const uint64_t Kept = ~(Writes[Id] | CallWrites[Id]);
    bool Changed = false;
    for (size_t A = 0; A < K; ++A) {
      uint64_t In =
          Id == EntryBlock ? uint64_t(1) << HeldArguments[A].second : 0;
      for (uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
        In |= HeldOut[Pred * K + A];
      Held[Id * K + A] = In;
      uint64_t Out = In & Kept;
      if (In)
        for (const CellValue &C : Body.outs(Body.Blocks[Id]))
          if (const unsigned Index = CellIndex[C.Cell];
              Index < 64 && (Leaves[C.V] & In))
            Out |= uint64_t(1) << Index;
      Changed |= Out != HeldOut[Id * K + A];
      HeldOut[Id * K + A] = Out;
    }
    return Changed;
  });
  // What it reads of them: every use but what it passes later functions,
  // as each block's mask of those has it, and everything where a jump
  // nothing knows the destinations of goes.
  for (uint32_t Id : Graph.Order) {
    const bool Unknown = EndsUnknown(Id);
    for (size_t A = 0; A < K; ++A)
      if (ReadsItself(HeldArguments[A].second) &&
          ((ReadsNow[Id] & Held[Id * K + A]) ||
           (Unknown && HeldOut[Id * K + A])))
        OwnReads |= uint32_t(1) << HeldArguments[A].first;
  }
}

uint16_t FunctionFlow::forwarded(const Statement &S) const {
  return leftAlone(S) & MayBePassed;
}

uint16_t FunctionFlow::forwardedAsShown(const Statement &S,
                                        uint16_t Forwarded) const {
  // Where each kind has registers of its own, what the block wrote is last.
  if (!Forwarded || (!Registers.SharesArgumentPositions && !S.ArgumentsWritten))
    return 0;
  CalleeFacts Nothing;
  Nothing.ArgumentsKnown = false;
  const uint16_t Listed = listed(S, &Nothing);
  const unsigned Integers = Registers.IntegerArguments.size();
  return Forwarded &
         static_cast<uint16_t>((Listed & lowWords(std::min(Integers, 8u))) |
                               (uint32_t(Listed >> Integers) << 8));
}

uint16_t FunctionFlow::leftAlone(const Statement &S) const {
  // A cell neither the block before the transfer nor any path to the block
  // wrote or lost to a call still holds what the function was passed.
  if (leftByChance(S))
    return 0;
  const unsigned Integers = Registers.IntegerArguments.size();
  uint32_t Alone = S.ArgumentsInherited & InheritedIn[S.Block] &
                   lowWords(Integers + Registers.positionalFloats());
  // Most blocks that inherit any follow none that wrote a cell.
  if (const uint64_t Written = WrittenIn[S.Block];
      Written || !Overflowed.empty())
    for (uint32_t Left = Alone; Left; Left &= Left - 1) {
      const unsigned P = llvm::countr_zero(Left);
      const uint8_t Index =
          CellIndex[P < Integers ? Registers.IntegerArguments[P]
                                 : Registers.FloatArguments[P - Integers]];
      if (Index == Untracked || (Index != Unread && ((Written >> Index) & 1)))
        Alone &= ~(uint32_t(1) << P);
    }
  return static_cast<uint16_t>((Alone & lowWords(Integers)) |
                               ((Alone >> Integers) << 8));
}

namespace {
// A byte condition stored in the tested register, alongside its unmodified
// high bytes or alone, where nothing reads those, is still the branch's
// predicate.
bool savedBranchByte(const ValueGraph &Values, Value V, Value Condition,
                     uint32_t Cell, uint32_t Block) {
  if (!Condition || Values.node(Condition).Size != 1)
    return false;
  if (const auto &N = Values.node(V); N.Opcode == NdOp::INT_ZEXT)
    return N.A == Condition;
  Value Old = NoValue, New = NoValue;
  if (!Values.lowBytesWritten(V, Old, New) || New != Condition)
    return false;
  const auto &High = Values.node(Old);
  return High.Kind == ValueKind::Entry && High.A == Cell && High.B == Block;
}

// Match the value actually tested, allowing a register-width
// extension or a view of its low bytes, not a different expression
// that happens to read the same cells.
bool testedPart(const ValueGraph &Values, Value Condition, Value V) {
  if (!Condition)
    return false;
  const auto &Test = Values.node(Condition);
  if (Test.Opcode != NdOp::INT_LESS && Test.Opcode != NdOp::INT_LESSEQUAL)
    return false;
  const Value Part = Values.isConstant(Test.A)   ? Test.B
                     : Values.isConstant(Test.B) ? Test.A
                                                 : NoValue;
  if (!Part)
    return false;
  const auto &Write = Values.node(V);
  const auto &View = Values.node(Part);
  return Part == V ||
         ((Write.Opcode == NdOp::INT_ZEXT || Write.Opcode == NdOp::INT_SEXT) &&
          Part == Write.A) ||
         (View.Opcode == NdOp::SUBBYTES && View.A == V &&
          Values.asConstant(View.B) == 0);
}

// A low scalar lane from this block's input, not another value
// computed from the same register.
bool lowEntryWord(const ValueGraph &Values, Value V, uint32_t Cell,
                  uint32_t Block) {
  const auto &Word = Values.node(V);
  if (Word.Opcode != NdOp::SUBBYTES || Word.Size != 4 ||
      Values.asConstant(Word.B) != 0)
    return false;
  const auto &Input = Values.node(Word.A);
  return Input.Kind == ValueKind::Entry && Input.A == Cell && Input.B == Block;
}

// A vector AND can clear the sign of the scalar before its bits
// reach the integer cell. Prove the actual mask, not just its address.
bool scalarMagnitude(const ValueGraph &Values, const BinaryImage &Image,
                     Value V, uint32_t Float, uint32_t Block) {
  const auto &Bits = Values.node(V);
  if (Bits.Opcode != NdOp::INT_AND || Bits.Size != 4)
    return false;
  const Value Mask = lowEntryWord(Values, Bits.A, Float, Block)   ? Bits.B
                     : lowEntryWord(Values, Bits.B, Float, Block) ? Bits.A
                                                                  : NoValue;
  const auto &Low = Values.node(Mask);
  if (Low.Opcode != NdOp::SUBBYTES || Low.Size != 4 ||
      Values.asConstant(Low.B) != 0)
    return false;
  const auto &Load = Values.node(Low.A);
  if (Load.Kind != ValueKind::Load ||
      Load.Aux != static_cast<uint8_t>(NdMemoryAddressSpace::Default))
    return false;
  const auto Address = Values.asConstant(Load.A);
  return Address && readImmutableImageScalar(Image, *Address, 4) == 0x7fffffff;
}

bool floatingArithmetic(NdOp Op) {
  return Op == NdOp::FLOAT_ADD || Op == NdOp::FLOAT_SUB ||
         Op == NdOp::FLOAT_MULT || Op == NdOp::FLOAT_DIV;
}

bool mergedBits(const ValueGraph &Values, Value Operand, Value V) {
  const auto &N = Values.node(Operand);
  return N.Opcode == NdOp::INT_OR && (N.A == V || N.B == V);
}

// Follow only floating arithmetic back to a numeric conversion.
// Neither a load address nor an unfinished search proves a use.
bool convertedOperand(const ValueGraph &Values, Value Result,
                      const ValueNode &Write) {
  if ((Write.Opcode != NdOp::INT_ZEXT && Write.Opcode != NdOp::INT_SEXT) ||
      !Result || !floatingArithmetic(Values.node(Result).Opcode))
    return false;
  llvm::SmallVector<Value, 8> Work{Result};
  unsigned Left = fast::limits::kMaxPassedResultNodes;
  while (!Work.empty() && Left) {
    --Left;
    const auto &Part = Values.node(Work.pop_back_val());
    if ((Part.Opcode == NdOp::FLOAT_INT2FLOAT ||
         Part.Opcode == NdOp::FLOAT_UINT2FLOAT) &&
        Part.A == Write.A)
      return true;
    if (floatingArithmetic(Part.Opcode)) {
      Work.push_back(Part.A);
      Work.push_back(Part.B);
    }
  }
  return false;
}
} // namespace

void FunctionFlow::findResultCell(const FunctionGraph &Graph,
                                  const FunctionBody &Body) {
  ReturnsFloatCell = TakesFloatCell = false;
  const uint32_t Float = Registers.FloatResult;
  if (ReturnsNothing || StackResult >= 0 || StatedResult != Result::Unknown ||
      Registers.IntegerResult == UINT32_MAX || Float == UINT32_MAX)
    return;
  const bool IsArgument = !Registers.FloatArguments.empty() &&
                          Registers.FloatArguments.front() == Float;
  bool FloatAlone = false;
  // The returns whose integer cell holds what the ways to them left there.
  llvm::SmallVector<uint32_t, 16> Handing;
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    TakesFloatCell |= IsArgument && (B.ResultUses[1] & ResultReadFirst) &&
                      !writtenOnEntry(Id, Float);
    const llvm::ArrayRef<Statement> Statements = Body.statements(B);
    if (Statements.empty() || Statements.back().Kind != StatementKind::Return)
      continue;
    const uint8_t Cleared = clearedResults(Id);
    // A value written for the return is one nothing read since.
    if (!(Cleared & (IntegerResultCleared | IntegerResultLeftOver))) {
      if (IntegerUnread[Id] & SomePath)
        return;
      Handing.push_back(Id);
    }
    FloatAlone |=
        (FloatUnread[Id] & AllPaths) && !(Cleared & FloatResultCleared);
  }
  if (!FloatAlone)
    return;
  // One the function made and only copied is a result as well.
  llvm::SmallDenseSet<uint32_t, 32> Asked(Handing.begin(), Handing.end());
  while (!Handing.empty()) {
    const uint32_t Id = Handing.pop_back_val();
    const uint8_t Uses = Body.Blocks[Id].ResultUses[0];
    if (Uses & (ResultWritten | ResultLeftByCall)) {
      if (leavesUntakenInteger(Body, Id))
        return;
    } else if (!(Uses & ResultReadFirst)) {
      for (const uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
        if (Asked.insert(Pred).second)
          Handing.push_back(Pred);
    }
  }
  ReturnsFloatCell = true;
}

bool FunctionFlow::leavesUntakenInteger(const FunctionBody &Body,
                                        uint32_t Id) const {
  const BlockBody &B = Body.Blocks[Id];
  if (!(B.ResultUses[0] & ResultWritten) ||
      (B.ResultUses[0] & ResultTakenSince))
    return false;
  Value Left = NoValue;
  for (const CellValue &Out : Body.outs(B))
    if (Out.Cell == Registers.IntegerResult)
      Left = Out.V;
  // Equal constants are one value, wherever each came from.
  if (Left == NoValue || Values.isConstant(Left))
    return false;
  // At most copied: the copy may be taken before it is widened.
  const auto Unwidened = [&](Value V) {
    while (Values.isOperation(V, NdOp::INT_ZEXT) ||
           Values.isOperation(V, NdOp::INT_SEXT))
      V = Values.node(V).A;
    return V;
  };
  const Value Made = Unwidened(Left);
  llvm::SmallVector<Value, 32> Work;
  llvm::SmallDenseSet<Value, 32> Seen;
  const auto Take = [&](Value V) {
    if (V != NoValue && Seen.insert(V).second)
      Work.push_back(V);
  };
  // Flags say how it was made, and a floating register may be where it is from.
  for (const CellValue &Out : Body.outs(B)) {
    if (Out.Cell == Registers.IntegerResult || !Registers.isGeneral(Out.Cell))
      continue;
    Value Held = Unwidened(Out.V);
    while (Values.isOperation(Held, NdOp::SUBBYTES))
      Held = Unwidened(Values.node(Held).A);
    if (Held != Made)
      Take(Held);
  }
  for (const Statement &S : Body.statements(B))
    if (S.Kind != StatementKind::Return)
      forEachUse(Body, S, Take);
  while (!Work.empty()) {
    const Value V = Work.pop_back_val();
    if (V == Left || V == Made)
      return false;
    const ValueNode &N = Values.node(V);
    switch (N.Kind) {
    case ValueKind::Operation:
      Take(N.C);
      [[fallthrough]];
    case ValueKind::Piece:
      Take(N.B);
      [[fallthrough]];
    case ValueKind::Load:
      Take(N.A);
      break;
    default:
      break;
    }
  }
  return true;
}

void FunctionFlow::analyzeResultSources(const FunctionGraph &Graph,
                                        const FunctionBody &Body) {
  ForwardInteger = ForwardFloat = false;
  PreferFloat = false;
  const uint32_t Integer = Registers.IntegerResult;
  const uint32_t Float = Registers.FloatResult;
  // A single block has neither another exit nor a join to reconsider.
  if (Graph.Order.size() < 2 || ReturnsNothing || StackResult >= 0 ||
      Body.OpaqueFloating || Body.UnverifiedReturn || Body.StoppedAtGap ||
      !Body.Unknowns.empty() || Integer == UINT32_MAX ||
      CellIndex[Integer] >= 64 ||
      (Float != UINT32_MAX && CellIndex[Float] >= 64))
    return;

  // Only a cell read before any write to it can be a forwarded argument.
  bool FloatInput = false;
  bool IntegerExit = false, FloatExit = false;
  bool IntegerInput = false;
  bool IntegerWritten = false, FloatWritten = false;
  const bool Dedicated = Registers.DedicatedIntegerResult;
  bool CopiedInput = false, BoundInput = false, OtherInteger = false;
  bool TestedInput = false, ScratchOnly = true;
  bool AllFloat = true;
  bool ClearFloat = false;
  bool TestedInteger = false;
  bool MaskedInput = false;
  uint32_t RangeTest = NoBlock, SignTest = NoBlock, Shared = NoBlock;
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    const auto Statements = Body.statements(B);
    const bool Returns =
        !Statements.empty() && Statements.back().Kind == StatementKind::Return;
    if (B.LastCall != NoStatement || Graph.Blocks[Id].LandingPad ||
        clearedResults(Id) || (Last[Id] && !Returns) ||
        (!Statements.empty() && Statements.back().hasUnknownSuccessor()))
      return;
    IntegerInput |=
        (B.ResultUses[0] & ResultReadFirst) && !writtenOnEntry(Id, Integer);
    IntegerExit |= Returns && (IntegerUnread[Id] & SomePath);
    // An integer-only convention can also return its first argument
    // unchanged. There is no floating result to distinguish from it.
    if (Float == UINT32_MAX)
      continue;
    const Value Condition =
        !Statements.empty() && Statements.back().Kind == StatementKind::Branch
            ? Statements.back().A
            : NoValue;
    FloatInput |=
        (B.ResultUses[1] & ResultReadFirst) && !writtenOnEntry(Id, Float);
    if (Dedicated && (B.ResultUses[0] & ResultWritten)) {
      for (const CellValue &C : Body.outs(B)) {
        if (C.Cell != Integer)
          continue;
        const ValueNode &N = Values.node(C.V);
        const bool Input = N.Kind == ValueKind::Entry && N.A == Float &&
                           !writtenOnEntry(N.B, Float);
        CopiedInput |= Input;
        // The cell may instead hold a bound tested against the bits
        // of the incoming floating argument in this same block.
        bool Bound = false;
        if (Id == Graph.Entry && N.Kind == ValueKind::Constant &&
            !(B.ResultUses[1] & ResultWritten) && Condition) {
          const ValueNode &Test = Values.node(Condition);
          Bound = Test.Kind == ValueKind::Operation &&
                  (Test.Opcode == NdOp::INT_LESS ||
                   Test.Opcode == NdOp::INT_LESSEQUAL) &&
                  (Test.A == C.V || Test.B == C.V) &&
                  leaves(Condition) == (uint64_t(1) << CellIndex[Float]);
        }
        BoundInput |= Bound;
        // A test of the argument's own bits, not just a copy.
        TestedInput |= Input && Id == Graph.Entry &&
                       (B.ResultUses[0] & ResultReadSince) && Condition &&
                       leaves(Condition) == (uint64_t(1) << CellIndex[Float]);
        if (!MaskedInput && (Input || Bound))
          continue;
        OtherInteger = true;
        // The entry comes first. Only a tested copy or magnitude
        // there needs the more expensive checks on subsequent writes.
        if (Id == Graph.Entry && Image && Registers.LittleEndian &&
            N.Opcode == NdOp::INT_ZEXT && (B.ResultUses[0] & ResultReadSince) &&
            !(B.ResultUses[1] & ResultWritten) && !writtenOnEntry(Id, Float) &&
            testedPart(Values, Condition, C.V) &&
            scalarMagnitude(Values, *Image, N.A, Float, Id)) {
          MaskedInput = true;
          continue;
        }
        if ((!TestedInput && !MaskedInput) || !ScratchOnly)
          continue;
        Value FloatOut = NoValue;
        for (const CellValue &Out : Body.outs(B))
          if (Out.Cell == Float)
            FloatOut = Out.V;
        const auto &Result = Values.node(FloatOut);
        const bool Arithmetic = FloatOut && floatingArithmetic(Result.Opcode);
        const bool Branch = Condition != NoValue;
        const bool ReadFirst = B.ResultUses[0] & ResultReadFirst;
        const bool ReadSince = B.ResultUses[0] & ResultReadSince;
        const bool WritesFloat = B.ResultUses[1] & ResultWritten;
        const bool FreshFloat = FloatUnread[Id] & AllPaths;
        if (MaskedInput) {
          // The range arm forwards the input; the sign arm computes
          // a new scalar. Account for each integer write exactly once.
          if (!Branch || !ReadSince || N.Opcode != NdOp::INT_ZEXT ||
              Values.node(N.A).Size != 4 || writtenOnEntry(Id, Float)) {
            ScratchOnly = false;
            continue;
          }
          const auto &Word = Values.node(N.A);
          const auto &Test = Values.node(Condition);
          const bool Range =
              Word.Opcode == NdOp::INT_ADD && Values.isConstant(Word.B) &&
              lowEntryWord(Values, Word.A, Integer, Id) &&
              testedPart(Values, Condition, C.V) && ReadFirst && !WritesFloat;
          const bool Sign = lowEntryWord(Values, N.A, Float, Id) &&
                            Test.Opcode == NdOp::INT_SLESS && Test.A == N.A &&
                            Values.asConstant(Test.B) == 0 && WritesFloat &&
                            FreshFloat;
          if (Range && RangeTest == NoBlock)
            RangeTest = Id;
          else if (Sign && SignTest == NoBlock)
            SignTest = Id;
          else
            ScratchOnly = false;
          continue;
        }
        ScratchOnly = (ReadFirst &&
                       savedBranchByte(Values, C.V, Condition, Integer, Id)) ||
                      (N.Opcode == NdOp::INT_AND && ReadSince && WritesFloat &&
                       FreshFloat &&
                       (Arithmetic && (Result.A == C.V || Result.B == C.V))) ||
                      (N.Opcode == NdOp::INT_RIGHT && Branch && ReadSince &&
                       ((leaves(C.V) == (uint64_t(1) << CellIndex[Integer]) ||
                         leaves(C.V) == (uint64_t(1) << CellIndex[Float])) &&
                        testedPart(Values, Condition, C.V))) ||
                      (N.Opcode == NdOp::INT_ZEXT && Branch && ReadSince &&
                       ((leaves(C.V) == (uint64_t(1) << CellIndex[Integer]) ||
                         leaves(C.V) == (uint64_t(1) << CellIndex[Float])) &&
                        testedPart(Values, Condition, C.V))) ||
                      (N.Opcode == NdOp::INT_LEFT && ReadSince && WritesFloat &&
                       FreshFloat &&
                       (Arithmetic && (mergedBits(Values, Result.A, C.V) ||
                                       mergedBits(Values, Result.B, C.V)))) ||
                      (N.Opcode == NdOp::INT_ZEXT && ReadSince && WritesFloat &&
                       FreshFloat && convertedOperand(Values, FloatOut, N));
      }
    }
    TestedInteger |= (TestedInput || MaskedInput) &&
                     (B.ResultUses[0] & ResultReadFirst) &&
                     !(B.ResultUses[0] & ResultWritten) && Condition &&
                     leaves(Condition) == (uint64_t(1) << CellIndex[Integer]);
    if (!Returns)
      continue;
    if (MaskedInput && !(FloatUnread[Id] & AllPaths)) {
      ScratchOnly &= Shared == NoBlock && (FloatUnread[Id] & SomePath);
      Shared = Id;
    }
    AllFloat &= (FloatUnread[Id] & AllPaths) != 0;
    ClearFloat |=
        (FloatUnread[Id] & AllPaths) && !(IntegerUnread[Id] & SomePath);
    FloatExit |= (FloatUnread[Id] & SomePath) != 0;
    IntegerWritten |= writtenBefore(Id, Integer);
    FloatWritten |= writtenBefore(Id, Float);
  }
  FloatInput &= !Registers.FloatArguments.empty() &&
                Registers.FloatArguments.front() == Float;
  IntegerInput &= !Registers.IntegerArguments.empty() &&
                  Registers.IntegerArguments.front() == Integer;

  // Keep the original argument on a separate, unwritten return only
  // with evidence of the same result channel on another path. A return
  // under a condition of its own is one too.
  ForwardInteger = IntegerInput && IntegerExit && !FloatWritten;
  ForwardFloat = FloatInput && FloatExit && !IntegerWritten;

  // A test of the input's bits can leave its old integer copy or a
  // comparison limit alongside a new floating value. Don't discard a
  // genuine integer computation.
  PreferFloat = Dedicated && FloatInput && !OtherInteger && FloatExit &&
                !IntegerExit && (CopiedInput || BoundInput);
  // A tested bit copy can also leave a control predicate or a
  // temporary used to form the floating result. Account for every
  // other integer write before reconsidering a shared return.
  PreferFloat |= Dedicated && FloatInput && FloatExit && TestedInput &&
                 OtherInteger && ScratchOnly && ClearFloat && TestedInteger &&
                 (AllFloat || !IntegerExit);
  // Both tests must lead directly to the same mixed return.
  // Every other return already has a fresh scalar on all paths.
  if (MaskedInput && FloatInput && ScratchOnly && Shared != NoBlock) {
    const auto Preds = Graph.preds(Graph.Blocks[Shared]);
    PreferFloat |= Preds.size() == 2 &&
                   (llvm::is_contained(Preds, RangeTest) &&
                    llvm::is_contained(Preds, SignTest) && ClearFloat &&
                    TestedInteger && !IntegerExit && !AllFloat);
  }
}

bool FunctionFlow::returnsInteger(const Statement &S) const {
  if (ReturnsNothing || StatedResult == Result::Floating ||
      Registers.IntegerResult == UINT32_MAX)
    return false;
  if (clearedResults(S.Block) & IntegerResultLeftOver)
    return false;
  return (ForwardInteger || ReturnsArgument ||
          writtenBefore(S.Block, Registers.IntegerResult)) &&
         !returnsFloat(S);
}

bool FunctionFlow::returnsFloat(const Statement &S) const {
  if (ReturnsNothing || StatedResult == Result::Integer ||
      Registers.FloatResult == UINT32_MAX)
    return false;
  if (StackResult >= 0)
    return StackResult == 1;
  if (StatedResult == Result::Floating)
    return ReturnsArgument || writtenBefore(S.Block, Registers.FloatResult);
  // Cleared with the registers a call may change, it holds no result.
  if (clearedResults(S.Block) & FloatResultCleared)
    return false;
  if (ForwardFloat || PreferFloat)
    return true;
  // A function returns in one cell: a call's leavings, or what was written
  // for a use of its own, are no result where another return shows the cell.
  if (ReturnsFloatCell)
    return TakesFloatCell || writtenBefore(S.Block, Registers.FloatResult);
  if (!writtenBefore(S.Block, Registers.FloatResult))
    return false;
  // Of two cells a call may have left its result in, neither says more: that
  // the one called leaves the integer one alone is no floating result handed
  // back.
  if (Registers.IntegerResult == UINT32_MAX ||
      !(writtenBefore(S.Block, Registers.IntegerResult) ||
        (IntegerUnread[S.Block] & PastCall)))
    return true;
  return (FloatUnread[S.Block] & AllPaths) &&
         !(IntegerUnread[S.Block] & SomePath);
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

namespace {

/// The bytes of a value of \p Size bytes, as a mask with one bit a byte.
uint64_t byteMask(unsigned Size) {
  return Size >= 64 ? ~uint64_t(0) : (uint64_t(1) << Size) - 1;
}

/// The bytes \p Bits has a bit set in.
uint64_t bytesOf(uint64_t Bits) {
  uint64_t Mask = 0;
  for (unsigned K = 0; K < 8; ++K)
    if ((Bits >> (8 * K)) & 0xff)
      Mask |= uint64_t(1) << K;
  return Mask;
}

/// All bits of the low eight of \p Bytes.
uint64_t bitsOf(uint64_t Bytes) {
  uint64_t Bits = 0;
  for (unsigned K = 0; K < 8; ++K)
    if ((Bytes >> K) & 1)
      Bits |= uint64_t(0xff) << (8 * K);
  return Bits;
}

/// Calls \p Take with each operand of \p N and the bytes of it that the
/// bytes \p Read of N's value take. A write of part of a value keeps the
/// rest of it; a choice takes only its condition.
template <typename Fn>
void takenBytes(const ValueGraph &Values, const ValueNode &N, uint64_t Read,
                Fn Take) {
  switch (N.Kind) {
  case ValueKind::Load:
    Take(N.A, ~uint64_t(0));
    break;
  case ValueKind::Piece: {
    const uint64_t Part = byteMask(Values.node(N.B).Size) << N.C;
    Take(N.B, (Read & Part) >> N.C);
    Take(N.A, Read & ~Part);
    break;
  }
  case ValueKind::Operation:
    switch (N.Opcode) {
    case NdOp::SUBBYTES:
      Take(N.A, Read << Values.constantBits(N.B));
      break;
    case NdOp::INT_ZEXT:
      Take(N.A, Read);
      break;
    case NdOp::INT_SEXT: {
      // The bytes past the operand repeat its top byte.
      const unsigned Size = Values.node(N.A).Size;
      Take(N.A,
           Read | ((Read & ~byteMask(Size)) && Size ? uint64_t(1) << (Size - 1)
                                                    : 0));
      break;
    }
    case NdOp::SELECT:
      // Only the condition says which choice is read: code that runs
      // under a condition, as ARM's does, chooses a register a call left
      // only where the other choice is taken.
      Take(N.A, ~uint64_t(0));
      break;
    case NdOp::CONCAT: {
      const unsigned Low = Values.node(N.B).Size;
      Take(N.B, Read);
      Take(N.A, Low >= 64 ? 0 : Read >> Low);
      break;
    }
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR: {
      // Byte by byte; an and takes none of an operand's bytes where the
      // other's are zero, as past the end of a narrower one.
      uint64_t Kept = Read;
      if (N.Opcode == NdOp::INT_AND)
        for (Value Side : {N.A, N.B}) {
          const ValueNode &By = Values.node(Side);
          if (Values.isConstant(Side) && By.Size <= 8)
            Kept &= bytesOf(Values.constantBits(Side));
          else if (By.Kind == ValueKind::Operation &&
                   By.Opcode == NdOp::INT_ZEXT)
            Kept &= byteMask(Values.node(By.A).Size);
        }
      // Of a number shifted by a constant, the bits a mask keeps.
      if (N.Opcode == NdOp::INT_AND && N.Size <= 8 && Values.isConstant(N.B))
        if (const ValueNode &Moved = Values.node(N.A);
            Moved.Kind == ValueKind::Operation &&
            (Moved.Opcode == NdOp::INT_LEFT || Moved.Opcode == NdOp::INT_RIGHT))
          if (const auto By = Values.asConstant(Moved.B); By && *By < 64) {
            const uint64_t Bits = Values.constantBits(N.B) & bitsOf(Kept);
            Take(Moved.A,
                 bytesOf(Moved.Opcode == NdOp::INT_LEFT ? Bits >> *By
                                                        : Bits << *By));
            break;
          }
      Take(N.A, Kept);
      Take(N.B, Kept);
      break;
    }
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_MULT: {
      // Nothing above a byte reaches it.
      const uint64_t Below = byteMask(llvm::bit_width(Read));
      Take(N.A, Below);
      Take(N.B, Below);
      break;
    }
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT: {
      // Bytes of a number shifted by a constant are those of the number so
      // many bits away.
      const auto By = Values.asConstant(N.B);
      if (!By || *By >= 64 || N.Size > 8) {
        Take(N.A, ~uint64_t(0));
        Take(N.B, ~uint64_t(0));
        break;
      }
      const uint64_t Bits = bitsOf(Read);
      Take(N.A,
           bytesOf(N.Opcode == NdOp::INT_LEFT ? Bits >> *By : Bits << *By));
      break;
    }
    default:
      Take(N.A, ~uint64_t(0));
      Take(N.B, ~uint64_t(0));
      Take(N.C, ~uint64_t(0));
      break;
    }
    break;
  default:
    break;
  }
}

} // namespace

void FunctionFlow::secondResultsRead(
    const FunctionGraph &Graph, const FunctionBody &Body,
    llvm::SmallVectorImpl<uint32_t> &Calls,
    llvm::SmallVectorImpl<PassedResult> &Passed) const {
  Calls.clear();
  Passed.clear();
  const uint32_t High = Registers.IntegerResultHigh;
  if (High == UINT32_MAX || CellIndex[High] >= Tracked.size())
    return;
  const size_t Nodes = Values.size();
  const size_t Blocks = Graph.Blocks.size();
  const uint64_t HighBit = uint64_t(1) << CellIndex[High];
  const auto Leaves = [&](uint32_t Id) {
    return Body.Blocks[Id].ResultOf[1] != NoStatement &&
           (LiveOut[Id] & HighBit);
  };
  const auto LeavesToKnown = [](const Statement &S) {
    return S.A == NoValue && (S.Kind == StatementKind::Call ||
                              S.Kind == StatementKind::TailCall ||
                              S.Kind == StatementKind::RunsInto ||
                              (S.Kind == StatementKind::ComputedJump &&
                               S.Jump == JumpKind::Tail && S.ThroughSlot));
  };
  // The argument positions a transfer may pass one at. What a function whose
  // facts are still to come takes is known when they are.
  const uint16_t Positions = llvm::maskTrailingOnes<uint16_t>(std::min<size_t>(
      16, Registers.IntegerArguments.size() + Registers.FloatArguments.size()));
  const auto MayTake = [&](const Statement &S) {
    return later(S) ? Positions : passed(S);
  };
  // The argument whose register is the second result's too, if one is. Where
  // no instruction moved it there, a transfer passes on what a call left in
  // that register, or its callee takes no such argument, or none in this
  // call. Where one register holds any number, few functions return a value
  // of two, and its parts go to arguments in a row: a transfer passes it on
  // where the argument before is the first result of the same call.
  const size_t Kept = llvm::find(Registers.IntegerArguments, High) -
                      Registers.IntegerArguments.begin();
  const auto PassesBoth = [&](llvm::ArrayRef<Value> Operands) {
    if (Registers.returnsPairs())
      return true;
    if (!Kept || Operands[Kept - 1] == NoValue)
      return false;
    const ValueNode &First = Values.node(Operands[Kept - 1]);
    const ValueNode &Second = Values.node(Operands[Kept]);
    if (Second.Kind == ValueKind::Result)
      return First.Kind == ValueKind::Result && First.A == Second.A &&
             First.B == 0;
    return First.Kind == ValueKind::Entry &&
           First.A == Registers.IntegerResult && First.B == Second.B;
  };
  // A block before may have made the call: what the register holds there on
  // is known without what later blocks read of it, which a callee whose
  // facts are still to come does not tell yet.
  const auto KeptUntouched = [&](const ValueNode &N) {
    return (N.Kind == ValueKind::Result && N.B == ValueGraph::SecondResult) ||
           (N.Kind == ValueKind::Entry && N.A == High);
  };
  if (Kept < Registers.IntegerArguments.size())
    for (uint32_t Id : Graph.Order)
      for (const Statement &S : Body.statements(Body.Blocks[Id])) {
        if (!LeavesToKnown(S))
          continue;
        const llvm::ArrayRef<Value> Operands = Body.operands(S);
        if (Kept >= Operands.size())
          continue;
        const ValueNode &N = Values.node(Operands[Kept]);
        if (!KeptUntouched(N) || !PassesBoth(Operands) ||
            !((MayTake(S) >> Kept) & 1))
          continue;
        const auto Pass = [&](uint32_t Call) {
          Passed.push_back({Call,
                            static_cast<uint32_t>(&S - Body.Statements.data()),
                            static_cast<uint8_t>(Kept), /*Stack=*/false});
        };
        if (N.Kind == ValueKind::Result)
          Pass(N.A);
        else if (N.B < Blocks)
          for (uint32_t Pred : Graph.preds(Graph.Blocks[N.B]))
            if (const uint32_t Call = Body.Blocks[Pred].ResultOf[1];
                Call != NoStatement)
              Pass(Call);
      }
  // Where no instruction reads one, in the block that made it or in a later
  // one, no value is made of any, and nothing else reads one.
  if (!(Body.HasSecondResults && Body.ReadsSecondResults) &&
      llvm::none_of(Graph.Order, Leaves))
    return;

  // What a second result can reach: the values made from one, and the
  // tracked registers that carry such a value out of a block or into one.
  // Nothing else is read for one.
  std::vector<uint8_t> Taint(Nodes, 0);
  std::vector<uint64_t> TaintIn(Blocks, 0), TaintOut(Blocks, 0);
  for (;;) {
    for (Value V = 1; V < Nodes; ++V) {
      const ValueNode &N = Values.node(V);
      uint8_t Now = 0;
      switch (N.Kind) {
      case ValueKind::Result:
        Now = N.B == ValueGraph::SecondResult;
        break;
      case ValueKind::Entry:
        Now = N.B < Blocks && CellIndex[N.A] < 64 &&
              ((TaintIn[N.B] >> CellIndex[N.A]) & 1);
        break;
      case ValueKind::Load:
        Now = Taint[N.A];
        break;
      case ValueKind::Operation:
        Now = Taint[N.A] | Taint[N.B] | Taint[N.C];
        break;
      case ValueKind::Piece:
        Now = Taint[N.A] | Taint[N.B];
        break;
      default:
        break;
      }
      Taint[V] = Now;
    }
    // The blocks to their own fixed point; the values again only where
    // what a block starts with changed.
    bool InChanged = false;
    for (bool Moved = true; Moved;) {
      Moved = false;
      for (uint32_t Id : Graph.Order) {
        const BlockBody &B = Body.Blocks[Id];
        uint64_t In = 0;
        for (uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
          In |= TaintOut[Pred];
        uint64_t Out = In & ~(Writes[Id] | CallWrites[Id]);
        if (Leaves(Id))
          Out |= HighBit;
        for (const CellValue &Held : Body.outs(B))
          if (const uint8_t Index = CellIndex[Held.Cell];
              Index < 64 && Taint[Held.V])
            Out |= uint64_t(1) << Index;
        if (In != TaintIn[Id]) {
          TaintIn[Id] = In;
          InChanged = Moved = true;
        }
        if (Out != TaintOut[Id]) {
          TaintOut[Id] = Out;
          Moved = true;
        }
      }
    }
    if (!InChanged)
      break;
  }
  uint64_t Carriers = 0;
  for (uint32_t Id : Graph.Order)
    Carriers |= TaintIn[Id] | TaintOut[Id];
  // The values a second result reaches, the last made first.
  llvm::SmallVector<Value, 64> Reached;
  for (Value V = static_cast<Value>(Nodes); V-- > 1;)
    if (Taint[V])
      Reached.push_back(V);
  if (!Carriers && Reached.empty())
    return;
  // The tracked registers that carry one, numbered from zero.
  std::array<uint8_t, 64> Place{};
  size_t Cells = 0;
  for (unsigned C = 0; C < 64; ++C)
    if ((Carriers >> C) & 1)
      Place[C] = static_cast<uint8_t>(Cells++);
  const auto PlaceOf = [&](uint32_t Cell) -> int {
    const uint8_t Index = CellIndex[Cell];
    return Index < 64 && ((Carriers >> Index) & 1) ? Place[Index] : -1;
  };

  // Which bytes of each such value something reads: a statement reads all
  // of what it names, a later block what it reads of a register, and a
  // value as much of each operand as its own bytes read take. A write of
  // part of a register keeps the rest of what was there, which is read
  // only where the value it makes is read there.
  std::vector<uint64_t> Demand(Nodes, 0);
  // By block and carrying register: the bytes later blocks read of what
  // it holds where the block ends, and those the block reads of what it
  // holds where the block starts.
  std::vector<uint64_t> Out(Blocks * Cells, 0), In(Blocks * Cells, 0);
  const auto Operand = [&](Value V, uint64_t Read) {
    if (V != NoValue && Taint[V])
      Demand[V] |= Read & byteMask(Values.node(V).Size);
  };
  // A store to a frame slot nothing reads stores nothing anything reads,
  // where no address of the frame at or below the slot is a value of its
  // own, since an address reaches up from where it points: GCC pushes a
  // register only to keep the stack aligned for a call. Found only where a
  // second result may be stored.
  bool Frames = false;
  int64_t Reachable = INT64_MAX;
  llvm::SmallVector<std::pair<int64_t, int64_t>, 32> FrameReads;
  const auto ReadFrame = [&] {
    Frames = true;
    const auto Escapes = [&](Value V) {
      if (V != NoValue && Values.isStack(V))
        Reachable = std::min(Reachable, Values.stackOffset(V));
    };
    // Only what something reads counts: the flags of an instruction that
    // moves the stack pointer are made of frame addresses and read by none.
    std::vector<uint8_t> Live(Nodes, 0);
    const auto Mark = [&](Value V) {
      if (V != NoValue)
        Live[V] = 1;
    };
    for (uint32_t Id : Graph.Order) {
      const BlockBody &B = Body.Blocks[Id];
      for (const Statement &S : Body.statements(B)) {
        if (S.Kind == StatementKind::Store) {
          Mark(S.A);
          Mark(S.B);
          Escapes(S.B);
          if (S.Space != 0)
            Escapes(S.A);
          continue;
        }
        forEachUse(Body, S, Mark, /*Written=*/true);
        forEachUse(Body, S, Escapes, /*Written=*/true);
      }
      for (const CellValue &Held : Body.outs(B))
        if (Held.Cell != Registers.StackPointer && liveOut(Id, Held.Cell))
          Mark(Held.V);
    }
    for (Value V = static_cast<Value>(Nodes); V-- > 1;) {
      if (!Live[V])
        continue;
      const ValueNode &N = Values.node(V);
      if (N.Kind == ValueKind::Load) {
        if (N.Aux == 0 && Values.isStack(N.A)) {
          const int64_t At = Values.stackOffset(N.A);
          FrameReads.push_back({At, At + N.Size});
        } else {
          Escapes(N.A);
        }
        Mark(N.A);
      } else if (N.Kind == ValueKind::Operation) {
        for (Value Operand : {N.A, N.B, N.C}) {
          Escapes(Operand);
          Mark(Operand);
        }
      } else if (N.Kind == ValueKind::Piece) {
        for (Value Operand : {N.A, N.B}) {
          Escapes(Operand);
          Mark(Operand);
        }
      }
    }
  };
  const auto Unread = [&](const Statement &S) {
    if (!Body.Unknowns.empty() || S.Space != 0 || !Values.isStack(S.A))
      return false;
    if (!Frames)
      ReadFrame();
    const int64_t At = Values.stackOffset(S.A);
    return At + int64_t(S.Size) <= Reachable &&
           llvm::none_of(FrameReads, [&](const std::pair<int64_t, int64_t> &R) {
             return R.first < At + int64_t(S.Size) && At < R.second;
           });
  };
  for (bool Changed = true; Changed;) {
    for (Value V : Reached)
      Demand[V] = 0;
    for (uint32_t Id : Graph.Order) {
      const BlockBody &B = Body.Blocks[Id];
      for (const Statement &S : Body.statements(B)) {
        // What a transfer passes is left to Passed: before its parameters
        // are known a callee is taken to read every argument register set
        // and every word stored above the stack pointer, which may hold
        // what an earlier call left there, as a push that only keeps the
        // stack aligned does.
        if (S.Kind == StatementKind::Call ||
            S.Kind == StatementKind::TailCall ||
            S.Kind == StatementKind::RunsInto ||
            (S.Kind == StatementKind::ComputedJump &&
             S.Jump == JumpKind::Tail)) {
          Operand(S.A, ~uint64_t(0));
          continue;
        }
        if (S.Kind == StatementKind::Store &&
            (!Taint[S.A] && !Taint[S.B] || (Taint[S.B] && Unread(S))))
          continue;
        forEachUse(Body, S, [&](Value V) { Operand(V, ~uint64_t(0)); });
      }
      for (const CellValue &Held : Body.outs(B))
        if (const int C = PlaceOf(Held.Cell); C >= 0)
          Operand(Held.V, Out[Id * Cells + C]);
    }
    std::fill(In.begin(), In.end(), 0);
    for (Value V : Reached) {
      const uint64_t Read = Demand[V];
      if (!Read)
        continue;
      const ValueNode &N = Values.node(V);
      if (N.Kind == ValueKind::Entry) {
        if (const int C = PlaceOf(N.A); C >= 0 && N.B < Blocks)
          In[N.B * Cells + C] |= Read;
        continue;
      }
      takenBytes(Values, N, Read, Operand);
    }
    // What a block's successors read of a register, through those that
    // leave it as they find it.
    Changed = false;
    for (bool Moved = true; Moved;) {
      Moved = false;
      for (size_t K = Graph.Order.size(); K-- > 0;) {
        const uint32_t Id = Graph.Order[K];
        for (uint64_t Left = Carriers; Left; Left &= Left - 1) {
          const unsigned Bit = llvm::countr_zero(Left);
          const size_t C = Place[Bit];
          const uint64_t Mask = uint64_t(1) << Bit;
          uint64_t Read = 0;
          Graph.forEachSuccessor(Graph.Blocks[Id], [&](uint32_t To) {
            Read |= In[To * Cells + C];
            if (!((Writes[To] | CallWrites[To]) & Mask))
              Read |= Out[To * Cells + C];
          });
          uint64_t &Now = Out[Id * Cells + C];
          if ((Now | Read) != Now) {
            Now |= Read;
            Moved = Changed = true;
          }
        }
      }
    }
  }
  for (Value V : Reached)
    if (const ValueNode &N = Values.node(V); Demand[V] &&
                                             N.Kind == ValueKind::Result &&
                                             N.B == ValueGraph::SecondResult)
      Calls.push_back(N.A);
  // A second result a block leaves in the register, which a later block
  // reads.
  if (const int C = PlaceOf(High); C >= 0)
    for (uint32_t Id : Graph.Order)
      if (const uint32_t Call = Body.Blocks[Id].ResultOf[1];
          Call != NoStatement && Out[Id * Cells + C])
        Calls.push_back(Call);

  // The second results the arguments of each transfer to a known
  // destination carry, through the bytes each value takes of its operands.
  llvm::SmallDenseMap<Value, uint64_t, 32> Seen;
  llvm::SmallVector<std::pair<Value, uint64_t>, 32> Work;
  llvm::SmallDenseMap<int64_t, Value, 8> Words;
  for (uint32_t Id : Graph.Order)
    for (const Statement &S : Body.statements(Body.Blocks[Id])) {
      const uint32_t To = static_cast<uint32_t>(&S - Body.Statements.data());
      if (!LeavesToKnown(S))
        continue;
      const llvm::ArrayRef<Value> Operands = Body.operands(S);
      const auto Carried = [&](Value Argument, uint8_t Position, bool Stack) {
        if (Argument == NoValue || !Taint[Argument])
          return;
        if (!Stack && Position == Kept && KeptUntouched(Values.node(Argument)))
          return;
        Seen.clear();
        Work.clear();
        Work.push_back({Argument, ~uint64_t(0)});
        const auto Push = [&](Value V, uint64_t Read) {
          if (V == NoValue || !Taint[V])
            return;
          Read &= byteMask(Values.node(V).Size);
          uint64_t &Had = Seen[V];
          if (!Read || (Had | Read) == Had ||
              Seen.size() > limits::kMaxPassedResultNodes)
            return;
          Had |= Read;
          Work.push_back({V, Read});
        };
        while (!Work.empty()) {
          const auto [V, Read] = Work.pop_back_val();
          const ValueNode &N = Values.node(V);
          switch (N.Kind) {
          case ValueKind::Result:
            if (N.B == ValueGraph::SecondResult)
              Passed.push_back({N.A, To, Position, Stack});
            break;
          case ValueKind::Entry:
            // As a block before it left it.
            if (N.A == High && N.B < Blocks)
              for (uint32_t Pred : Graph.preds(Graph.Blocks[N.B]))
                if (const uint32_t Call = Body.Blocks[Pred].ResultOf[1];
                    Call != NoStatement)
                  Passed.push_back({Call, To, Position, Stack});
            break;
          default:
            takenBytes(Values, N, Read, Push);
            break;
          }
        }
      };
      const uint16_t InRegisters = MayTake(S);
      for (unsigned K = 0; K < 16 && K < Operands.size(); ++K)
        if ((InRegisters >> K) & 1)
          Carried(Operands[K], static_cast<uint8_t>(K), false);
      // The words of a call on the stack: what its block stored from the
      // stack pointer up since its last call, as far as they go without a
      // gap. Before the callee's facts are known the call lists none.
      if (S.Kind != StatementKind::Call || !Registers.ListsStackArguments)
        continue;
      const Value Top = Operands[Operands.size() - S.StackArguments - 1];
      if (!Values.isStack(Top))
        continue;
      const unsigned Word = Registers.stackWord();
      Words.clear();
      bool Carries = false;
      for (uint32_t I = To; I-- > Body.Blocks[Id].FirstStatement;) {
        const Statement &T = Body.Statements[I];
        if (T.Kind == StatementKind::Call)
          break;
        if (T.Kind == StatementKind::Store && T.Space == 0 &&
            (T.Size == Word ||
             (!Registers.ArgumentsOnStack && T.Size < Word)) &&
            Values.isStack(T.A) &&
            Values.stackAfter(T.A) == Values.stackAfter(Top)) {
          Words.try_emplace(Values.stackOffset(T.A), T.B);
          Carries |= Taint[T.B] != 0;
        }
      }
      if (!Carries)
        continue;
      // Where the outgoing words lie in room the frame keeps for them, a
      // store there carries a value on only to a word the call lists.
      const unsigned Shows = Registers.ArgumentsOnStack
                                 ? limits::kMaxStackArguments
                                 : S.StackArguments;
      for (unsigned K = 0; K < Shows; ++K) {
        const auto Stored =
            Words.find(Values.stackOffset(Top) + Registers.StackArgumentsFrom +
                       int64_t(K) * Word);
        if (Stored == Words.end())
          break;
        // A word the callee does not take carries nothing to it.
        if (K < S.StackArguments &&
            Operands[Operands.size() - S.StackArguments + K] == NoValue)
          continue;
        Carried(Stored->second, static_cast<uint8_t>(K), true);
      }
    }
}

namespace {

/// Runs of consecutive argument words touched by frame stores. A narrow
/// pointer can occupy either half of a word, and the arguments preceding
/// it may have been stored in other blocks. Include all stores when the
/// calling convention cannot list those arguments. A limit on how many
/// arguments are printed cannot prove a later word safe.
class StoredArgumentWords {
  using Run = std::pair<int64_t, int64_t>;
  llvm::SmallVector<Run, 16> Runs;

public:
  bool collect(const FunctionBody &Body, const ValueGraph &Values,
               int64_t Word) {
    for (uint32_t Id : Body.FrameStores) {
      const auto &S = Body.Statements[Id];
      const int64_t At = Values.stackOffset(S.A);
      int64_t End;
      if (!S.Size || llvm::AddOverflow(At, int64_t(S.Size), End))
        return false;
      Runs.emplace_back(llvm::divideFloorSigned(At, Word),
                        llvm::divideCeilSigned(End, Word));
    }
    llvm::sort(Runs);
    size_t Count = 0;
    for (const auto &[First, End] : Runs) {
      if (Count && First <= Runs[Count - 1].second)
        Runs[Count - 1].second = std::max(End, Runs[Count - 1].second);
      else
        Runs[Count++] = {First, End};
    }
    Runs.resize(Count);
    return true;
  }

  /// Extend the listed outgoing area over the run starting at the call.
  bool extend(int64_t First, int64_t Word, int64_t &Base) const {
    if (First % Word)
      return false;
    auto It =
        llvm::upper_bound(Runs, First / Word, [](int64_t At, const Run &R) {
          return At < R.first;
        });
    if (It == Runs.begin() || std::prev(It)->second <= First / Word)
      return true;
    int64_t End;
    if (llvm::MulOverflow(std::prev(It)->second, Word, End))
      return false;
    Base = std::max(Base, End);
    return true;
  }
};

} // namespace

std::optional<size_t>
FunctionFlow::unprovedSlot(const FunctionGraph &Graph, const FunctionBody &Body,
                           llvm::ArrayRef<Assumptions::Slot> Slots,
                           bool &RecheckSlots) {
  if (Slots.empty())
    return std::nullopt;
  if (!Body.Unknowns.empty())
    return 0;
  const unsigned ArgumentWord = Registers.stackWord();
  StoredArgumentWords Narrow;
  if (Registers.SignedPointerBytes &&
      !Narrow.collect(Body, Values, ArgumentWord))
    return 0;
  // The words the block stored into the frame since its last call.
  llvm::SmallVector<int64_t, 16> Stored;
  // The stores the evaluation was given, of each slot, that store it.
  llvm::SmallVector<llvm::SmallVector<va_t, 4>, 2> Found(Slots.size());
  llvm::SmallVector<uint8_t, 4> Preserved(Slots.size());
  static_assert(
      fast::limits::kMaxAssumedSlots <=
      std::numeric_limits<decltype(BlockBody::AssumedSlotReads)>::digits);
  std::vector<uint8_t> Saved(Graph.Blocks.size()), Changed(Graph.Blocks.size());
  llvm::SmallVector<uint32_t, 8> Work;
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    // Every store and every call has to be placed in the frame. Where
    // the stack pointer is not a known address of it as the block starts
    // or ends, a store through a computed address may be one through the
    // stack pointer, and so may what a call is passed.
    Stored.clear();
    std::fill(Preserved.begin(), Preserved.end(), 1);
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
            return 0;
          continue;
        }
        const int64_t At = Values.stackOffset(S.A);
        for (size_t K = 0; K < Slots.size(); ++K)
          if (Slots[K].observeStore(Values, At, S, Preserved[K])) {
            Saved[Id] |= uint8_t(1u << K);
            if (!llvm::is_contained(Found[K], S.Address))
              Found[K].push_back(S.Address);
          }
        if (S.Size == ArgumentWord)
          Stored.push_back(At);
        continue;
      }
      if (S.Kind != StatementKind::Call && S.Kind != StatementKind::Intrinsic &&
          S.Kind != StatementKind::Atomic)
        continue;
      if (!Placed)
        return 0;
      if (S.Kind != StatementKind::Call)
        continue;
      // What lies below the stack pointer at a call is the callee's frame,
      // as is any room the convention reserves for register arguments.
      // The words the call lists and those the block stored consecutively
      // start above that room. A stack word need not be pointer-sized.
      const llvm::ArrayRef<Value> Operands = Body.operands(S);
      const Value Top = Operands[Operands.size() - S.StackArguments - 1];
      if (!Values.isStack(Top))
        return 0;
      unsigned Words = S.StackArguments;
      const auto SP = Values.stackOffset(Top);
      const unsigned Limit =
          std::max<unsigned>(Words, fast::limits::kMaxStackArguments);
      if (SP > INT64_MAX - Registers.StackArgumentsFrom -
                   int64_t(Limit) * ArgumentWord)
        return 0;
      const int64_t First = SP + Registers.StackArgumentsFrom;
      // With a fixed outgoing area, its lowest unused word can hold a
      // local. Count consecutive stores as possible arguments only while
      // the call's shape leaves the number of words open.
      const auto *Callee =
          Registers.ListsStackArguments ? calleeOf(S) : nullptr;
      const bool Open = Registers.ArgumentsOnStack || !Callee ||
                        !Callee->ArgumentsKnown || Callee->Variadic ||
                        Callee->Counted;
      if (Open && !Registers.SignedPointerBytes)
        for (unsigned K = 0; K < fast::limits::kMaxStackArguments; ++K) {
          if (!llvm::is_contained(Stored, First + int64_t(K) * ArgumentWord))
            break;
          Words = std::max(Words, K + 1);
        }
      int64_t Base = First + int64_t(Words) * ArgumentWord;
      if (Open && Registers.SignedPointerBytes &&
          !Narrow.extend(First, ArgumentWord, Base))
        return 0;
      for (const auto &[K, Slot] : llvm::enumerate(Slots)) {
        if (Slot.Offset >= Base)
          continue;
        if (Slot.Offset >= First && !Callee && S.A == NoValue &&
            !S.ThroughSlot && Facts && Facts->Later && Facts->Later(S.Target))
          RecheckSlots = true;
        return K;
      }
      Stored.clear();
    }
    for (size_t K = 0; K < Slots.size(); ++K)
      if (!Preserved[K])
        Changed[Id] |= uint8_t(1u << K);
    if (Changed[Id])
      Work.push_back(Id);
  }
  for (size_t K = 0; K < Slots.size(); ++K)
    if (Found[K].size() != 1 + Slots[K].Others.size())
      return K;
  // The evaluator stops using a changed word inside its block. Check all
  // paths from each such exit to a speculative read, including back edges.
  // A verified save cuts off the incoming change for successors. A later
  // overwrite in the same block has already seeded a change of its own.
  while (!Work.empty()) {
    const uint32_t Id = Work.pop_back_val();
    uint8_t Invalid = 0;
    Graph.forEachSuccessor(Graph.Blocks[Id], [&](uint32_t To) {
      Invalid |= Changed[Id] & Body.Blocks[To].AssumedSlotReads;
      const uint8_t New = Changed[Id] & ~Saved[To] & ~Changed[To];
      if (New) {
        Changed[To] |= New;
        Work.push_back(To);
      }
    });
    if (Invalid)
      return llvm::countr_zero(Invalid);
  }
  // An address reaches up from where it points: none at or below a slot
  // is a value of its own.
  markUses(Graph, Body);
  for (Value V = 1; V < Values.size(); ++V)
    if ((Used[V] & 1) && Values.isStack(V)) {
      const int64_t At = Values.stackOffset(V);
      for (const auto &[K, Slot] : llvm::enumerate(Slots))
        if (At <= Slot.Offset ||
            frameSlotsOverlap(At, 1, Slot.Offset, Slot.Bytes))
          return K;
    }
  return std::nullopt;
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
    // It stores an argument cell's incoming value, which nothing else in
    // its block may read.
    bool Argument = false;
    // The entire incoming word is passed by value at a terminal jump.
    bool Tail = false;
  };
  bool HasTail = false;
  llvm::SmallVector<Candidate, 8> Candidates;
  const auto IsArgument = [&](uint32_t Cell) {
    return llvm::is_contained(Registers.IntegerArguments, Cell) ||
           llvm::is_contained(Registers.FloatArguments, Cell);
  };
  // A value every landing pad starts with, as the exception object, which
  // each block only pads lead to has as it was entered, as an argument is.
  const auto PadValue = [&](const ValueNode &N) {
    return N.B < Graph.Blocks.size() && Graph.Blocks[N.B].LandingPad &&
           Graph.Blocks[N.B].PredCount == 0 &&
           Registers.sharedAtLandingPads(N.A);
  };
  // Where arguments are passed on the stack, the stores of the words a
  // transfer lists as well: the block's last store of each word before
  // the transfer, of the value listed. The text passes the value there.
  const unsigned Word = Registers.stackWord();
  // Whether a call may take words of the stack nothing says it takes: its
  // registers all have arguments, and what is known of the function called
  // does not say how many words follow them. Of a later function that is
  // still to come: the text shows what it takes, and callers are told then.
  const auto MayTakeWords = [&](const Statement &S) {
    if (Registers.ArgumentsOnStack || later(S))
      return false;
    if (const CalleeFacts *Callee = Facts && S.A == NoValue
                                        ? Facts->find(S.Target, S.ThroughSlot)
                                        : nullptr;
        Callee && Callee->ArgumentsKnown && !Callee->Variadic)
      return false;
    const unsigned All = lowWords(Registers.IntegerArguments.size());
    return All && (listed(S) & All) == All;
  };
  const bool PrivateWords =
      Registers.PreservesArgumentWords &&
      llvm::none_of(Body.Statements, [](const Statement &S) {
        return S.Kind == StatementKind::Call ||
               S.Kind == StatementKind::TailCall;
      });
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    uint32_t SinceCall = B.FirstStatement;
    size_t PushedSinceCall = Candidates.size();
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount; ++I) {
      const Statement &S = Body.Statements[I];
      if (S.StackArguments != 0) {
        const llvm::ArrayRef<Value> Operands = Body.operands(S);
        const unsigned Start = Operands.size() - S.StackArguments;
        if (const Value Top = Operands[Start - 1]; Values.isStack(Top)) {
          const int64_t Base =
              Values.stackOffset(Top) + (S.Kind == StatementKind::Call
                                             ? Registers.StackArgumentsFrom
                                             : Registers.StackArgumentsAtEntry);
          const auto &Block = Graph.Blocks[Id];
          const bool Tail = S.Kind == StatementKind::TailCall &&
                            !S.ThroughSlot && S.A == NoValue &&
                            Registers.ListsStackArguments &&
                            Values.stackOffset(Top) == 0 &&
                            I + 1 == B.FirstStatement + B.StatementCount &&
                            Block.Taken == NoBlock && Block.Next == NoBlock &&
                            !Block.CaseCount;
          // Only the words actually passed need a reaching store. Search
          // back to the last call. The first write touching any byte of a
          // word decides it, even if it cannot supply that argument.
          for (unsigned K = 0; K < S.StackArguments; ++K) {
            const int64_t At = Base + int64_t(K) * Word;
            for (uint32_t J = I; J-- > SinceCall;) {
              const Statement &Write = Body.Statements[J];
              if (Write.Kind != StatementKind::Store || Write.Space != 0 ||
                  !Values.isStack(Write.A))
                continue;
              const int64_t Offset = Values.stackOffset(Write.A);
              if (!frameSlotsOverlap(At, Word, Offset, Write.Size))
                continue;
              // In a reserved argument area the move can be narrower
              // than a word. A pushed argument occupies a whole word.
              if (Offset == At && Write.B == Operands[Start + K] &&
                  (Write.Size == Word ||
                   (!Registers.ArgumentsOnStack && Write.Size < Word))) {
                const bool Passed =
                    Tail && Write.Size == Word && !Body.keepsIncomingStore(At);
                HasTail |= Passed;
                Candidates.push_back({At, Write.Size, J,
                                      K < S.StackArgumentsTaken
                                          ? Holds::TakenWord
                                          : Holds::ShownWord,
                                      /*Argument=*/false, Passed});
              }
              break;
            }
          }
        }
      }
      if (S.Kind == StatementKind::Call) {
        SinceCall = I + 1;
        // An argument pushed for a call that may take it is one it passes on.
        if (PushedSinceCall != Candidates.size() && MayTakeWords(S))
          Candidates.erase(
              std::remove_if(Candidates.begin() + PushedSinceCall,
                             Candidates.end(),
                             [](const Candidate &C) { return C.Argument; }),
              Candidates.end());
        PushedSinceCall = Candidates.size();
      }
      if (S.Kind != StatementKind::Store || S.Space != 0 ||
          !Values.isStack(S.A))
        continue;
      const int64_t At = Values.stackOffset(S.A);
      // Writing the incoming frame can change the destination of an
      // unproved transfer. Keep the store even when no local load follows.
      if (Body.keepsIncomingStore(At))
        continue;
      // The address a call of the next instruction pushes for the code
      // there to take: the text has the address where that code uses it.
      if (S.PushesNextAddress)
        Candidates.push_back({At, S.Size, I, Holds::Nothing});
      const ValueNode *Stored = &Values.node(S.B);
      // Only a push is there for the room: code no compiler improved also
      // moves each argument to its place in the frame. What a landing pad
      // starts with is no argument, however it is stored.
      // An x86-64 Linux leaf may save a whole argument register in its
      // private frame without a push. The caller can see incoming slots.
      const bool PrivateSave =
          PrivateWords && !S.Pushes && S.Size == Word && At <= -int64_t(Word) &&
          Stored->Kind == ValueKind::Entry &&
          llvm::is_contained(Registers.IntegerArguments, Stored->A) &&
          !writtenOnEntry(Id, Stored->A);
      if (!S.Pushes && !PrivateSave &&
          !(Stored->Kind == ValueKind::Entry && PadValue(*Stored)))
        continue;
      // What a call left undefined, and a register no call keeps as the
      // function was entered with it, are nobody's values.
      if (Stored->Kind == ValueKind::Clobbered ||
          (Stored->Kind == ValueKind::Entry && Stored->B == Graph.Entry &&
           Id == Graph.Entry && !IsArgument(Stored->A) &&
           Stored->A != Registers.StackPointer &&
           !Registers.CallPreserved[Stored->A])) {
        Candidates.push_back({At, S.Size, I, Holds::Nothing});
        continue;
      }
      // The incoming value whole, or bytes of it, as the AVR pushes the
      // bytes of a register pair one at a time.
      bool Whole = true;
      if (Stored->Kind == ValueKind::Operation &&
          Stored->Opcode == NdOp::SUBBYTES && Values.isConstant(Stored->B))
        if (const ValueNode &Of = Values.node(Stored->A);
            Of.Kind == ValueKind::Entry &&
            Values.constantBits(Stored->B) + S.Size <=
                Registers.cellBytes(Of.A)) {
          Stored = &Of;
          Whole = false;
        }
      // Where a pop can take back any room, so can a push make it with
      // whatever an argument register holds.
      if (Stored->Kind == ValueKind::Entry &&
          (Stored->B == Id || PadValue(*Stored)) &&
          (!Whole || S.Size == Registers.cellBytes(Stored->A)) &&
          IsArgument(Stored->A) &&
          (Registers.PopsRoom || !writtenOnEntry(Id, Stored->A)))
        Candidates.push_back({At, S.Size, I,
                              PrivateSave ? Holds::ShownWord : Holds::Nothing,
                              true});
    }
  }
  if (Candidates.empty())
    return false;
  const size_t Nodes = Values.size();
  markUses(Graph, Body);
  // Many calls can reuse the same few argument slots. If all candidate
  // bytes fit in one mask, collect reads once and test each store once.
  // Sparse or wide frames keep the individual overlap checks.
  constexpr unsigned Width = std::numeric_limits<uint64_t>::digits;
  const int64_t Base =
      llvm::min_element(Candidates, [](const Candidate &A, const Candidate &B) {
        return A.Offset < B.Offset;
      })->Offset;
  const bool Compact = llvm::all_of(Candidates, [&](const Candidate &C) {
    return C.Size <= Width &&
           uint64_t(C.Offset) - uint64_t(Base) <= Width - C.Size;
  });
  const auto Bytes = [&](int64_t Offset, unsigned Size) -> uint64_t {
    // A read may start below the first store and still overlap it.
    if (Offset < Base) {
      const uint64_t Before = uint64_t(Base) - uint64_t(Offset);
      return Before < Size ? byteMask(Size - Before) : 0;
    }
    const uint64_t Bit = uint64_t(Offset) - uint64_t(Base);
    return Bit < Width ? byteMask(Size) << Bit : 0;
  };
  uint64_t Read = 0, Reached = 0;
  uint32_t LastRead[Width] = {};
  llvm::SmallVector<ValueNode, 8> Loads;
  const auto Spoil = [&](int64_t Offset, unsigned Size) {
    if (Compact) {
      Reached |= Bytes(Offset, Size);
      return;
    }
    llvm::erase_if(Candidates, [&](const Candidate &C) {
      return frameSlotsOverlap(Offset, Size, C.Offset, C.Size);
    });
  };
  // The lowest frame address that is a value of its own, where any is.
  std::optional<int64_t> Lowest;
  for (Value V = 1; V < Nodes && !Candidates.empty(); ++V) {
    if (!Used[V])
      continue;
    const ValueNode &N = Values.node(V);
    if (N.Kind == ValueKind::Load && N.Aux == 0 && Values.isStack(N.A)) {
      const int64_t At = Values.stackOffset(N.A);
      if (const uint64_t Of = Compact ? Bytes(At, N.Size) : 0) {
        Read |= Of;
        if (HasTail)
          for (uint64_t Mask = Of; Mask; Mask &= Mask - 1) {
            auto &Last = LastRead[llvm::countr_zero(Mask)];
            Last = std::max(Last, N.B);
          }
        Loads.push_back(N);
      } else if (!Compact) {
        Spoil(At, N.Size);
      }
    }
    if ((Used[V] & 1) && Values.isStack(V)) {
      const int64_t At = Values.stackOffset(V);
      Spoil(At, 1);
      Lowest = Lowest ? std::min(*Lowest, At) : At;
    }
  }
  // A word pushed for the room can also be where a variable lives: each
  // load of its bytes is then of what a store that every path to it passes
  // after the push put there.
  const auto StoredSince = [&](const ValueNode &Load, const Candidate &C) {
    // The block the load's memory is of, or one it goes on unchanged from.
    uint32_t In = NoBlock;
    for (uint32_t Id : Graph.evaluationOrder())
      if (const uint32_t Ends = Body.Blocks[Id].OrderOut;
          Ends >= Load.B && (In == NoBlock || Ends < Body.Blocks[In].OrderOut))
        In = Id;
    if (In == NoBlock)
      return false;
    const uint32_t Pushed = Body.Statements[C.Statement].Block;
    const int64_t At = Values.stackOffset(Load.A);
    for (uint32_t I = 0; I < Body.Statements.size(); ++I) {
      const Statement &S = Body.Statements[I];
      if (S.Kind != StatementKind::Store || S.Space != 0 || I == C.Statement ||
          !Values.isStack(S.A) || Values.stackOffset(S.A) > At ||
          Values.stackOffset(S.A) + int64_t(S.Size) < At + int64_t(Load.Size))
        continue;
      if ((S.Block == Pushed ? I > C.Statement
                             : Graph.dominates(Pushed, S.Block)) &&
          (S.Block == In ? S.Order < Load.B : Graph.dominates(S.Block, In)))
        return true;
    }
    return false;
  };
  if (Lowest || Read)
    llvm::erase_if(Candidates, [&](const Candidate &C) {
      const uint64_t Own = Bytes(C.Offset, C.Size);
      if (Reached & Own)
        return true;
      // The call spells out the stored value. A load from the incoming
      // slot before the store reads the old value. Only a later load in
      // this terminal block can observe the new word. A store advances
      // the memory order after its inputs are read.
      if (C.Tail && !Lowest) {
        const auto &Write = Body.Statements[C.Statement];
        for (uint64_t Mask = Read & Own; Mask; Mask &= Mask - 1)
          if (LastRead[llvm::countr_zero(Mask)] > Write.Order)
            return true;
        return false;
      }
      if ((Read & Own) &&
          (C.What != Holds::Nothing ||
           llvm::any_of(Loads, [&](const ValueNode &Load) {
             return (Bytes(Values.stackOffset(Load.A), Load.Size) & Own) &&
                    !StoredSince(Load, C);
           })))
        return true;
      if (!Lowest)
        return false;
      return C.What == Holds::ShownWord ||
             (C.What == Holds::TakenWord &&
              (C.Offset >= *Lowest ||
               uint64_t(*Lowest) - uint64_t(C.Offset) < C.Size));
    });
  if (Candidates.empty())
    return false;
  UnreadStore.assign(Body.Statements.size(), 0);
  bool Changes = false;
  for (const Candidate &C : Candidates) {
    UnreadStore[C.Statement] = StoreUnread;
    Changes |= C.Argument;
  }
  return Changes;
}

void FunctionFlow::leaveOutDivisionChecks(const FunctionGraph &Graph,
                                          const FunctionBody &Body) {
  markUses(Graph, Body);
  UnreadStore.resize(Body.Statements.size(), 0);
  // Whether something reads bytes the division put into \p V: a read of a
  // register names what was written there rather than all it holds.
  const auto Reads = [&](Value V) {
    for (;;) {
      if (Used[V])
        return true;
      const ValueNode &N = Values.node(V);
      if (N.Kind == ValueKind::Piece) {
        if (Used[N.B])
          return true;
      } else if (N.Kind != ValueKind::Operation ||
                 (N.Opcode != NdOp::INT_ZEXT && N.Opcode != NdOp::SUBBYTES)) {
        return false;
      }
      V = N.A;
    }
  };
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount; ++I) {
      const Statement &S = Body.Statements[I];
      if (S.Kind != StatementKind::Intrinsic ||
          !Registers.ChecksDivision(S.Target))
        continue;
      for (Value Given : llvm::ArrayRef(Body.Operands)
                             .slice(S.FirstOperand + S.OperandCount, 2))
        if (Given != NoValue && Reads(Given))
          UnreadStore[I] = StoreUnread;
    }
  }
}

void FunctionFlow::blockReads(const FunctionBody &Body, uint32_t Id) {
  const bool Later = Facts && Facts->Later;
  uint64_t Mask = 0, Now = 0;
  for (const Statement &S : Body.statements(Body.Blocks[Id])) {
    // Everything but what a transfer to a later function passes in the
    // registers it set, which only the liveness counts.
    const bool Deferring = Later && later(S);
    forEachUse(
        Body, S,
        [&](Value V) {
          Mask |= Leaves[V];
          Now |= Leaves[V];
        },
        /*Written=*/false, Deferring);
    if (Deferring) {
      const llvm::ArrayRef<Value> Operands = Body.operands(S);
      for (uint16_t Set = passed(S); Set; Set &= Set - 1)
        Mask |= Leaves[Operands[llvm::countr_zero(Set)]];
    }
  }
  Reads[Id] = Mask;
  if (Later)
    ReadsNow[Id] = Now;
}

void FunctionFlow::computeLiveness(const FunctionGraph &Graph,
                                   const FunctionBody &Body) {
  const size_t Blocks = Graph.Blocks.size();
  const bool Later = Facts && Facts->Later;
  // What each block's statements read, whatever is live after it; and
  // while the facts of later functions are to come, what they read but
  // in what a transfer passes one of those.
  Reads.assign(Blocks, 0);
  ReadsNow.assign(Later ? Blocks : 0, 0);
  for (uint32_t Id : Graph.Order)
    blockReads(Body, Id);
  solveLiveness(Graph, Body);
}

void FunctionFlow::solveLiveness(const FunctionGraph &Graph,
                                 const FunctionBody &Body) {
  const size_t Blocks = Graph.Blocks.size();
  LiveOut.assign(Blocks, 0);
  LiveIn.assign(Blocks, 0);
  if (!Overflowed.empty()) {
    solveWideLiveness(Graph, Body);
    return;
  }
  propagate</*Forward=*/false>(Graph, [&](uint32_t Id) {
    const Block &G = Graph.Blocks[Id];
    const BlockBody &B = Body.Blocks[Id];
    uint64_t Out = 0;
    Graph.forEachSuccessor(G, [&](uint32_t S) { Out |= LiveIn[S]; });
    // During discovery an unresolved jump may lead anywhere. A reported
    // runtime exit keeps every written cell live, including earlier blocks'
    // writes, but does not prove any use of untouched argument registers.
    const llvm::ArrayRef<Statement> Statements = Body.statements(B);
    if (!Statements.empty() && Statements.back().hasUnknownSuccessor())
      Out |= Statements.back().Jump == JumpKind::Runtime ? WrittenOut[Id]
                                                         : ~uint64_t(0);
    uint64_t In = Reads[Id];
    uint64_t Defined = Writes[Id];
    for (const CellValue &Value : Body.outs(B))
      if (const unsigned Index = CellIndex[Value.Cell];
          Index < 64 && ((Out >> Index) & 1))
        In |= Leaves[Value.V];
    Defined |= CallWrites[Id];
    In |= Out & ~Defined;
    LiveOut[Id] = Out;
    const bool Changed = In != LiveIn[Id];
    LiveIn[Id] = In;
    return Changed;
  });
  if (UndemandedArguments && EntryBlock < Blocks)
    LiveIn[EntryBlock] &= ~UndemandedArguments;
}

uint64_t FunctionFlow::movedCell(Value V) const {
  for (;;) {
    const ValueNode &N = Values.node(V);
    Value Old = NoValue, New = NoValue;
    if (N.Kind == ValueKind::Entry)
      return Leaves[V];
    if (Values.lowBytesWritten(V, Old, New))
      V = New;
    else if (N.Kind == ValueKind::Piece ||
             (N.Kind == ValueKind::Operation &&
              (N.Opcode == NdOp::INT_ZEXT || N.Opcode == NdOp::INT_SEXT ||
               (N.Opcode == NdOp::SUBBYTES && Values.constantBits(N.B) == 0))))
      V = N.A;
    else
      return 0;
  }
}

void FunctionFlow::solveWideLiveness(const FunctionGraph &Graph,
                                     const FunctionBody &Body) {
  const size_t Blocks = Graph.Blocks.size();
  const size_t Words = wideWords();
  WideOut.assign(Blocks * Words, 0);
  WideIn.assign(Blocks * Words, 0);
  Followed.assign((Values.size() + 63) / 64, 0);
  // Each value is followed to the cells it is made from once, where a
  // statement reads it or a block leaves it in a cell a later one reads.
  bool Elsewhere = false;
  uint32_t Here = NoBlock;
  llvm::SmallVector<Value, 64> Open;
  const auto Take = [&](Value V) {
    uint64_t &Word = Followed[V / 64];
    const uint64_t Bit = uint64_t(1) << (V % 64);
    if (V != NoValue && !(Word & Bit)) {
      Word |= Bit;
      Open.push_back(V);
    }
  };
  const auto Read = [&](Value Whole) {
    for (Take(Whole); !Open.empty();) {
      const ValueNode &N = Values.node(Open.pop_back_val());
      switch (N.Kind) {
      case ValueKind::Entry: {
        if (ownsAtLandingPad(Graph, N))
          break;
        const uint32_t At = N.B < Blocks ? N.B : Here;
        Elsewhere |= At != Here;
        if (const uint8_t Index = CellIndex[N.A]; Index < 64) {
          LiveIn[At] |= uint64_t(1) << Index;
        } else if (Index == Untracked) {
          const unsigned Wide = WideIndex[N.A];
          WideIn[At * Words + Wide / 64] |= uint64_t(1) << (Wide % 64);
        }
        break;
      }
      case ValueKind::Load:
        Take(N.A);
        break;
      case ValueKind::Operation:
        Take(N.A);
        Take(N.B);
        Take(N.C);
        break;
      case ValueKind::Piece:
        Take(N.A);
        Take(N.B);
        break;
      default:
        break;
      }
    }
  };
  for (uint32_t Id : Graph.Order) {
    Here = Id;
    for (const Statement &S : Body.statements(Body.Blocks[Id]))
      forEachUse(Body, S, Read);
  }
  llvm::SmallVector<uint64_t, 8> Through(Words);
  do {
    Elsewhere = false;
    propagate</*Forward=*/false>(Graph, [&](uint32_t Id) {
      Here = Id;
      const BlockBody &B = Body.Blocks[Id];
      uint64_t Out = 0;
      uint64_t *const Outs = &WideOut[Id * Words];
      uint64_t *const Ins = &WideIn[Id * Words];
      Graph.forEachSuccessor(Graph.Blocks[Id], [&](uint32_t To) {
        Out |= LiveIn[To];
        for (size_t W = 0; W < Words; ++W)
          Outs[W] |= WideIn[To * Words + W];
      });
      // As in solveLiveness(); of the cells without a bit, all of them.
      const llvm::ArrayRef<Statement> Statements = Body.statements(B);
      if (!Statements.empty() && Statements.back().hasUnknownSuccessor()) {
        Out |= Statements.back().Jump == JumpKind::Runtime ? WrittenOut[Id]
                                                           : ~uint64_t(0);
        std::fill_n(Outs, Words, ~uint64_t(0));
      }
      LiveOut[Id] = Out;
      const uint64_t InBefore = LiveIn[Id];
      std::copy_n(Outs, Words, Through.begin());
      const auto Leaves = [&](uint32_t Cell) {
        const unsigned Wide = WideIndex[Cell];
        const uint64_t Bit = uint64_t(1) << (Wide % 64);
        Through[Wide / 64] &= ~Bit;
        return (Outs[Wide / 64] & Bit) != 0;
      };
      llvm::SmallVector<uint64_t, 8> WideBefore(Ins, Ins + Words);
      for (const CellValue &Held : Body.outs(B))
        if (const uint8_t Index = CellIndex[Held.Cell];
            Index < 64 ? (Out >> Index) & 1
                       : Index == Untracked && Leaves(Held.Cell))
          Read(Held.V);
      if (B.LastCall != NoStatement)
        for (uint32_t Cell : Overflowed)
          if (leftByCall(B, Cell))
            Leaves(Cell);
      LiveIn[Id] |= Out & ~(Writes[Id] | CallWrites[Id]);
      bool Changed = LiveIn[Id] != InBefore;
      for (size_t W = 0; W < Words; ++W) {
        Ins[W] |= Through[W];
        Changed |= Ins[W] != WideBefore[W];
      }
      return Changed;
    });
  } while (Elsewhere);
  if (UndemandedArguments && EntryBlock < Blocks)
    LiveIn[EntryBlock] &= ~UndemandedArguments;
}

namespace {

using WordReads = llvm::DenseMap<int64_t, unsigned>;

/// For each aligned local word outside every outgoing argument area, the
/// low bytes covering all its reloads. Include reads on every path, even
/// those before a store. stackLoadBytes separately rejects escaping frame
/// addresses. Only a complete call layout can bound the outgoing area.
WordReads privateWordReads(const FunctionBody &Body,
                           const RegisterModel &Registers,
                           const ValueGraph &Values, const CallFacts *Facts) {
  const unsigned Word = Registers.stackWord();
  if (Registers.LittleEndian || !Registers.ListsStackArguments ||
      !llvm::isPowerOf2_32(Word) || !Body.Unknowns.empty())
    return WordReads();
  int64_t First = INT64_MIN;
  for (const Statement &S : Body.Statements) {
    if (S.Kind == StatementKind::Store || S.Kind == StatementKind::Branch ||
        S.Kind == StatementKind::Return)
      continue;
    if (S.Kind != StatementKind::Call || S.A != NoValue || S.ThroughSlot ||
        !Facts || S.MissingStackInput)
      return WordReads();
    const auto *Callee = Facts->find(S.Target, S.ThroughSlot);
    const auto Args = Body.operands(S);
    if (!Callee || !Callee->Stated || !Callee->ArgumentsKnown ||
        Callee->Variadic || S.StackArguments < Callee->Arguments.Stack ||
        Args.size() <= S.StackArguments)
      return WordReads();
    const Value Top = Args[Args.size() - S.StackArguments - 1];
    const int64_t Size =
        Registers.StackArgumentsFrom + int64_t(S.StackArguments) * Word;
    if (!Values.isStack(Top) || Values.stackOffset(Top) > -Size)
      return WordReads();
    First = std::max(First, Values.stackOffset(Top) + Size);
  }

  WordReads Read;
  for (Value V = 1; V < Values.size(); ++V) {
    const auto &N = Values.node(V);
    if (N.Kind != ValueKind::Load || !Values.isStackRelative(N.A))
      continue;
    if (N.Aux || !Values.isStack(N.A))
      return WordReads();
    const int64_t At = Values.stackOffset(N.A);
    if (At >= 0)
      continue;
    const unsigned Inset = uint64_t(At) % Word;
    if (N.Size > Word - Inset)
      return WordReads();
    if (At - Inset >= First) {
      auto &Bytes = Read[At - Inset];
      Bytes = std::max(Bytes, Word - Inset);
    }
  }
  return Read;
}

} // namespace

template <bool StackLoads>
uint64_t FunctionFlow::demandedBytes(const FunctionGraph &Graph,
                                     const FunctionBody &Body, bool AnyResult,
                                     uint64_t Sought, uint64_t *Itself) const {
  const size_t Nodes = Values.size();
  const size_t Blocks = Graph.Blocks.size();
  const size_t Cells = Tracked.size();
  const size_t Integers = Registers.IntegerArguments.size();
  // Where the convention leaves the rest of a narrower argument's register
  // unspecified, low bytes the function wrote over what the register held
  // are all that a later call passes in it, whatever that call reads.
  const bool LowPasses = Registers.ExtendedArgumentBytes == 0;
  // A function that returns nothing is asked for what it would return.
  const unsigned Returned = AnyResult && ReturnsNothing
                                ? lowResult(Graph, Body, /*AnyResult=*/true)
                                : ResultBytes;
  // An output a successor reads may itself depend on another block's
  // output. Follow those dependencies directly: a chain of N additions
  // in N blocks must not need N walks of the entire graph.
  std::vector<size_t> &Work = Demanded.Work;
  std::vector<uint64_t> &Out = Demanded.Out;
  std::vector<uint64_t> &Grown = Demanded.Grown;
  std::vector<uint64_t> &Demand = Demanded.OfValue, &Asked = Demanded.Asked;
  Work.clear();
  Out.assign(Blocks * Cells, 0);
  Grown.assign(Blocks, 0);
  Demand.assign(Nodes, 0);
  Asked.assign((Nodes + 63) / 64, 0);
  const auto ReadsOut = [&](uint32_t Id, unsigned Index, uint64_t Read) {
    uint64_t &Now = Out[Id * Cells + Index];
    if (!(Read & ~Now))
      return;
    Now |= Read;
    if (!Grown[Id])
      Work.push_back(Id);
    Grown[Id] |= uint64_t(1) << Index;
  };
  // A read at the start of the entry block reaches the caller as well
  // as any loop back to that block. Other blocks just pass the read on.
  uint64_t AtEntry = 0;
  const auto ReadsEntry = [&](uint32_t Id, unsigned Index, uint64_t Read) {
    if (Id == EntryBlock)
      AtEntry |= uint64_t(1) << Index;
    for (uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
      if (Graph.Blocks[Pred].OrderIndex != NoBlock)
        ReadsOut(Pred, Index, Read);
  };
  const auto Operand = [&](Value V, uint64_t Read) {
    // A stack load can be independent of every tracked cell. Keep
    // those operands only for the stack walk.
    if (StackLoads ? V == NoValue : !Leaves[V])
      return;
    const ValueNode &N = Values.node(V);
    const uint64_t More = Read & byteMask(N.Size) & ~Demand[V];
    if (!More)
      return;
    Demand[V] |= More;
    // A cell at block entry has no local operands. Post the new bytes to
    // its predecessors directly, including backedges into the entry block.
    if (N.Kind == ValueKind::Entry) {
      if (const uint8_t Index = CellIndex[N.A]; Index < 64 && N.B < Blocks)
        ReadsEntry(N.B, Index, More);
      return;
    }
    uint64_t &Word = Asked[V / 64];
    if (!Word)
      Work.push_back(Blocks + V / 64);
    Word |= uint64_t(1) << (V % 64);
  };
  // A call reads the bytes of Mask of what it is passed in Cell, V.
  const auto Passes = [&](Value V, uint32_t Cell, uint64_t Mask) {
    const ValueNode &N = Values.node(V);
    if (N.Size > 8)
      Operand(V, Mask);
    else if (N.Kind == ValueKind::Entry && N.A == Cell && N.B < Blocks)
      ReadsEntry(N.B, CellIndex[Cell], (Mask & 0xff) << PassedShift);
    else if (const Value Low = Values.lowOnly(V); Low != NoValue)
      Operand(Low, Mask);
    else
      Operand(V, Mask);
  };
  WordReads Reloads;
  if constexpr (StackLoads)
    Reloads = privateWordReads(Body, Registers, Values, Facts);
  // What transfers to later functions pass is counted last, where it is to
  // be told from the rest.
  bool Deferring = Itself != nullptr, Deferred = false;
  const auto ReadBy = [&](const Statement &S, uint32_t I) {
    const auto Whole = [&](Value V) { Operand(V, ~uint64_t(0)); };
    switch (S.Kind) {
    case StatementKind::Store:
      if (StackLoads && !S.Space && Values.isStack(S.A)) {
        // Saving an incoming word across a call need not make its
        // padding observable. Keep the store itself at its original size.
        unsigned Bytes = S.Size;
        const auto &Stored = Values.node(S.B);
        if (Bytes == Registers.stackWord() && Stored.Kind == ValueKind::Load &&
            !Stored.Aux && Stored.Size == Bytes && Values.isStack(Stored.A) &&
            Values.stackOffset(Stored.A) >= Registers.StackArgumentsAtEntry)
          if (const unsigned Read = Reloads.lookup(Values.stackOffset(S.A)))
            Bytes = Read;
        Operand(S.B, byteMask(Bytes));
        return;
      }
      if (!storesForNothing(I))
        break;
      Whole(S.A);
      return;
    case StatementKind::Return:
      if (!AnyResult && !returnsInteger(S))
        break;
      Operand(Body.operands(S)[0],
              Returned ? byteMask(Returned) : ~uint64_t(0));
      if (AnyResult)
        Whole(Body.operands(S)[2]);
      return;
    case StatementKind::Call:
    case StatementKind::TailCall:
    case StatementKind::RunsInto: {
      const CalleeFacts *Callee = Facts && S.A == NoValue
                                      ? Facts->find(S.Target, S.ThroughSlot)
                                      : nullptr;
      const bool Later = Deferring && later(S);
      Deferred |= Later;
      forEachUnplaced(Body, S, Whole);
      forEachPassed(
          Body, S,
          [&](Value V, unsigned Position) {
            if (Position >= Integers) {
              Whole(V);
              return;
            }
            if (Later)
              return;
            // A callee that is known reads no more than its facts say.
            const uint32_t Cell = Registers.IntegerArguments[Position];
            const unsigned Width = Registers.cellBytes(Cell);
            const unsigned Declared =
                Callee ? Callee->declaredBytes(Position, Width) : 0;
            unsigned Bytes = Declared;
            if (Callee && !Bytes && Position < kParameterFacts)
              Bytes = Callee->Parameters[Position].bytes();
            const uint64_t Mask = Bytes ? byteMask(Bytes) : ~uint64_t(0);
            if (!Declared && LowPasses && CellIndex[Cell] < 64)
              Passes(V, Cell, Mask);
            else
              Operand(V, Mask);
          },
          /*Written=*/false);
      return;
    }
    case StatementKind::ComputedJump:
      if (S.Jump != JumpKind::Tail || !LowPasses)
        break;
      forEachUnplaced(Body, S, Whole);
      forEachPassed(
          Body, S,
          [&](Value V, unsigned Position) {
            if (Position < Integers &&
                CellIndex[Registers.IntegerArguments[Position]] < 64)
              Passes(V, Registers.IntegerArguments[Position], ~uint64_t(0));
            else
              Whole(V);
          },
          /*Written=*/false);
      return;
    default:
      break;
    }
    forEachUse(Body, S, Whole);
  };
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    // Code this reading does not have may read whatever solveLiveness()
    // keeps live for it.
    const llvm::ArrayRef<Statement> Statements = Body.statements(B);
    if (!Statements.empty() && Statements.back().hasUnknownSuccessor()) {
      const uint64_t Live = Statements.back().Jump == JumpKind::Runtime
                                ? WrittenOut[Id]
                                : ~uint64_t(0);
      for (unsigned Bit = 0; Bit < Cells; ++Bit)
        if ((Live >> Bit) & 1)
          ReadsOut(Id, Bit, byteMask(Registers.cellBytes(Tracked[Bit])));
    }
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount; ++I)
      ReadBy(Body.Statements[I], I);
    // Only a live cell outside the masks adds a use here. Unread cells
    // carry no demand, and tracked cells are visited as their bytes grow.
    if (!Overflowed.empty())
      for (const CellValue &Held : Body.outs(B))
        if (CellIndex[Held.Cell] == Untracked && liveOut(Id, Held.Cell))
          Operand(Held.V, ~uint64_t(0));
  }
  while (!Sought || (Sought & ~AtEntry)) {
    if (Work.empty()) {
      if (!Deferred)
        break;
      // Everything else is followed: now what later functions are passed.
      *Itself = AtEntry;
      Deferring = Deferred = false;
      for (uint32_t Id : Graph.Order) {
        const BlockBody &B = Body.Blocks[Id];
        for (uint32_t I = B.FirstStatement;
             I != B.FirstStatement + B.StatementCount; ++I)
          if (later(Body.Statements[I]))
            ReadBy(Body.Statements[I], I);
      }
      continue;
    }
    const size_t Item = Work.back();
    Work.pop_back();
    if (Item >= Blocks) {
      // A value's operands were made before it. Keep its bit set while
      // they are scheduled so this word is queued only once.
      const size_t Word = Item - Blocks;
      while (Asked[Word]) {
        const unsigned Bit = 63 - llvm::countl_zero(Asked[Word]);
        const Value V = static_cast<Value>(Word * 64 + Bit);
        const ValueNode &N = Values.node(V);
        // An ordinary load names a frame slot without using its
        // address as a value. Other uses can observe the whole slot.
        if (!StackLoads || N.Kind != ValueKind::Load || N.Aux ||
            !Values.isStack(N.A))
          takenBytes(Values, N, Demand[V], Operand);
        Asked[Word] ^= uint64_t(1) << Bit;
      }
      continue;
    }
    const auto Id = static_cast<uint32_t>(Item);
    const uint64_t More = std::exchange(Grown[Id], 0);
    // A cell the block leaves as it found it is read on every incoming
    // edge. A write instead demands the bytes of its value.
    for (uint64_t Through = More & ~(Writes[Id] | CallWrites[Id]); Through;
         Through &= Through - 1) {
      const unsigned Bit = llvm::countr_zero(Through);
      ReadsEntry(Id, Bit, Out[Id * Cells + Bit]);
    }
    if (!(More & Writes[Id]))
      continue;
    for (const CellValue &Held : Body.outs(Body.Blocks[Id])) {
      const uint8_t Index = CellIndex[Held.Cell];
      if (Index >= 64 || !((More >> Index) & 1))
        continue;
      const uint64_t Read = Out[Id * Cells + Index];
      Operand(Held.V, Read);
      if (Registers.cellBytes(Held.Cell) <= 8 && (Read >> PassedShift))
        Passes(Held.V, Held.Cell, Read >> PassedShift);
    }
  }
  if (Deferring)
    *Itself = AtEntry;
  return AtEntry;
}

llvm::ArrayRef<uint64_t>
FunctionFlow::stackLoadBytes(const FunctionGraph &Graph,
                             const FunctionBody &Body) const {
  demandedBytes</*StackLoads=*/true>(Graph, Body, /*AnyResult=*/true);
  for (Value V = 1; V < Values.size(); ++V)
    if (Demanded.OfValue[V] && Values.isStackRelative(V))
      return {};
  return Demanded.OfValue;
}

uint64_t FunctionFlow::undemandedArguments(const FunctionGraph &Graph,
                                           const FunctionBody &Body,
                                           uint64_t &ForLater) const {
  ForLater = 0;
  // The argument cells the liveness has read as the function was passed
  // them, of more than a byte, that some write of a few of a cell's bytes
  // keeps the rest of: everything else reads what it names.
  uint64_t Kept = 0;
  // Every piece is in the list, including the first one made from an
  // incoming register. Following an entire chain from each later write
  // would find that same entry once for every byte written.
  for (const Value V : Values.pieces()) {
    if (const ValueNode &N = Values.node(Values.node(V).A);
        N.Kind == ValueKind::Entry && CellIndex[N.A] < 64)
      Kept |= uint64_t(1) << CellIndex[N.A];
  }
  uint64_t Candidates = 0;
  for (uint32_t Cell : Registers.IntegerArguments)
    if (const uint8_t Index = CellIndex[Cell];
        Index < 64 && ((Kept & LiveIn[EntryBlock]) >> Index) & 1 &&
        Registers.cellBytes(Cell) > 1)
      Candidates |= uint64_t(1) << Index;
  if (!Candidates)
    return 0;
  uint64_t Itself = 0;
  const bool Later = Facts && Facts->Later;
  const uint64_t Read = demandedBytes(Graph, Body, /*AnyResult=*/false,
                                      Candidates, Later ? &Itself : nullptr);
  if (Later)
    ForLater = Candidates & Read & ~Itself;
  return Candidates & ~Read;
}

unsigned FunctionFlow::lowResult(const FunctionGraph &Graph,
                                 const FunctionBody &Body,
                                 bool AnyResult) const {
  const uint32_t Cell = Registers.IntegerResult;
  if (Cell == UINT32_MAX || llvm::none_of(Graph.Order, [&](uint32_t Id) {
        return Body.Blocks[Id].ResultLowBytes != 0;
      }))
    return 0;
  // By block: the widest such write some way to where it ends leaves in the
  // cell.
  std::vector<uint8_t> Low(Graph.Blocks.size(), 0);
  const uint64_t Bit =
      CellIndex[Cell] < 64 ? uint64_t(1) << CellIndex[Cell] : 0;
  propagate</*Forward=*/true>(Graph, [&](uint32_t Id) {
    uint8_t Bytes = Body.Blocks[Id].ResultLowBytes;
    if (!Bytes && !((Writes[Id] | CallWrites[Id]) & Bit))
      for (uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
        Bytes = std::max(Bytes, Low[Pred]);
    const bool Changed = Bytes != Low[Id];
    Low[Id] = Bytes;
    return Changed;
  });
  unsigned Bytes = 0;
  for (uint32_t Id : Graph.Order) {
    const llvm::ArrayRef<Statement> Statements =
        Body.statements(Body.Blocks[Id]);
    if (Statements.empty() || Statements.back().Kind != StatementKind::Return ||
        !(AnyResult || returnsInteger(Statements.back())))
      continue;
    // A value of two registers is as wide as both.
    if (Values.node(Body.operands(Statements.back())[0]).Size >
        Registers.cellBytes(Cell))
      return 0;
    Bytes = std::max<unsigned>(Bytes, Low[Id]);
  }
  return Bytes;
}

bool FunctionFlow::narrowWrites(const FunctionGraph &Graph, FunctionBody &Body,
                                ValueGraph &Graphed) const {
  // Low bytes written over what a register held, that a block leaves for
  // later ones.
  const auto Candidate = [&](uint32_t Id, const CellValue &Held) {
    const ValueNode &N = Values.node(Held.V);
    return N.Kind == ValueKind::Piece && N.C == 0 && N.Size <= 8 &&
           CellIndex[Held.Cell] < 64 && liveOut(Id, Held.Cell);
  };
  if (Values.pieces().empty() || Body.OpaqueFloating ||
      llvm::none_of(Graph.Order, [&](uint32_t Id) {
        return llvm::any_of(
            Body.outs(Body.Blocks[Id]),
            [&](const CellValue &Held) { return Candidate(Id, Held); });
      }))
    return false;
  demandedBytes(Graph, Body, /*AnyResult=*/true);
  const std::vector<uint64_t> &Out = Demanded.Out;
  bool Changed = false;
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    for (uint32_t I = B.FirstOut; I != B.FirstOut + B.OutCount; ++I) {
      CellValue &Held = Body.Outs[I];
      if (!Candidate(Id, Held))
        continue;
      const ValueNode N = Values.node(Held.V);
      // Low bytes written over what the register merely still held are all
      // a call is passed of it.
      uint64_t Read = Out[Id * Tracked.size() + CellIndex[Held.Cell]];
      if (N.Aux != ValueGraph::LowOnly)
        Read |= Read >> PassedShift;
      if (Read & 0xff & ~byteMask(Values.node(N.B).Size))
        continue;
      Held.V = Graphed.zeroExtended(N.B, N.Size);
      Changed = true;
    }
  }
  return Changed;
}

void FunctionFlow::reviseLiveness(const FunctionGraph &Graph,
                                  const FunctionBody &Body,
                                  llvm::ArrayRef<uint32_t> Saves) {
  // The statements whose marks change: the saves given before and now.
  Remarked.clear();
  if (Revised)
    for (uint32_t I = 0; I < UnreadStore.size(); ++I)
      if (UnreadStore[I] & StoreSave) {
        UnreadStore[I] &= ~StoreSave;
        Remarked.push_back(I);
      }
  Revised = !Saves.empty();
  if (Revised) {
    UnreadStore.resize(Body.Statements.size(), 0);
    for (const uint32_t I : Saves) {
      UnreadStore[I] |= StoreSave;
      Remarked.push_back(I);
    }
  }
  llvm::sort(Remarked);
  // What the blocks of those statements read, again; the others read as
  // they did.
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    const auto First = llvm::lower_bound(Remarked, B.FirstStatement);
    if (First != Remarked.end() && *First < B.FirstStatement + B.StatementCount)
      blockReads(Body, Id);
  }
  solveLiveness(Graph, Body);
  deferLaterReads(Graph, Body);
}

void FunctionFlow::forgetCells() {
  for (uint32_t Cell : Tracked)
    CellIndex[Cell] = Unread;
  for (uint32_t Cell : Overflowed)
    CellIndex[Cell] = Unread;
  Tracked.clear();
  Overflowed.clear();
}

bool FunctionFlow::carriesValue(uint32_t Cell) const {
  return Cell == Registers.IntegerResult ||
         Cell == Registers.IntegerResultHigh || Cell == Registers.FloatResult ||
         Cell == Registers.ResultAddress ||
         llvm::is_contained(Registers.IntegerArguments, Cell) ||
         llvm::is_contained(Registers.FloatArguments, Cell);
}

// A value every landing pad starts with, as the exception object or what the
// unwinder put back in a register a call keeps, is no cell a block reads where
// it starts, but a value of its own, as a constant is: a block that names it,
// as one past a pad's test of the selector, reads no register for it, and no
// edge enters a pad.
bool FunctionFlow::ownsAtLandingPad(const FunctionGraph &Graph,
                                    const ValueNode &N) const {
  return N.B < Graph.Blocks.size() && Graph.Blocks[N.B].LandingPad &&
         Graph.Blocks[N.B].PredCount == 0 && Registers.sharedAtLandingPads(N.A);
}

uint64_t FunctionFlow::collectCells(const FunctionGraph &Graph,
                                    const FunctionBody &Body) {
  // Nodes are made after their operands, so one pass in order gives each
  // the cells it reads.
  const size_t Nodes = Values.size();
  Leaves.assign(Nodes, 0);
  // Remember lengths, not pointers into arrays that can grow during printing.
  LowEntryReadCount = Values.lowEntryReads().size();
  LowArithmeticCount = Values.lowArithmetic().size();
  // Which of a node's three numbers are operands, by its kind. One that is
  // none is taken for NoValue, which has no leaves: what comes next in a
  // function is hard to foresee, and this looks at every value of it.
  struct Taken {
    uint32_t A = 0, B = 0, C = 0;
    uint64_t Loaded = 0;
  };
  static constexpr auto Operands = [] {
    std::array<Taken, 256> ByKind{};
    constexpr uint32_t All = ~uint32_t(0);
    ByKind[static_cast<uint8_t>(ValueKind::Load)] = {All, 0, 0, ~uint64_t(0)};
    ByKind[static_cast<uint8_t>(ValueKind::Operation)] = {All, All, All, 0};
    ByKind[static_cast<uint8_t>(ValueKind::Piece)] = {All, All, 0, 0};
    return ByKind;
  }();
  static_assert(NoValue == 0);
  uint64_t *const Leaf = Leaves.data();
  uint64_t Loaded = 0;
  const ValueNode *const Node = Values.nodes().data();
  const bool HasPads =
      llvm::any_of(Graph.Blocks, [](const Block &B) { return B.LandingPad; });
  for (Value V = 1; V < Nodes; ++V) {
    const ValueNode &N = Node[V];
    if (N.Kind == ValueKind::Entry) {
      if (!HasPads || !ownsAtLandingPad(Graph, N))
        if (const unsigned Index = track(N.A); Index < 64)
          Leaf[V] = uint64_t(1) << Index;
      continue;
    }
    const Taken &Of = Operands[static_cast<uint8_t>(N.Kind)];
    const uint64_t Cells =
        Leaf[N.A & Of.A] | Leaf[N.B & Of.B] | Leaf[N.C & Of.C];
    Leaf[V] = Cells;
    Loaded |= Cells & Of.Loaded;
  }
  LoadLeaves = Loaded;

  // The cells that carry results, and those a block writes, have a place
  // in the masks whether or not anything reads their incoming value.
  uint64_t Results = 0;
  for (uint32_t Cell : {Registers.IntegerResult, Registers.IntegerResultHigh,
                        Registers.FloatResult})
    if (Cell != UINT32_MAX)
      if (const unsigned Index = track(Cell); Index < 64)
        Results |= uint64_t(1) << Index;
  // Tracking assigns a stable bit on first use. Collect the writes in
  // the same order, before projecting call clobbers onto the full set.
  const size_t Blocks = Graph.Blocks.size();
  Writes.assign(Blocks, 0);
  Rebinds.assign(Blocks, 0);
  Reassigns.assign(Blocks, 0);
  for (uint32_t Id : Graph.Order) {
    uint64_t Written = 0, Moved = 0;
    for (const CellValue &Out : Body.outs(Body.Blocks[Id]))
      if (const unsigned Index = track(Out.Cell); Index < 64) {
        const uint64_t Bit = uint64_t(1) << Index;
        Written |= Bit;
        // Few are made from what the cell itself held.
        if ((Leaves[Out.V] & Bit) && moved(Out.V, Out.Cell, Id, Bit))
          Moved |= Bit;
      }
    Writes[Id] = Written;
    Rebinds[Id] = Reassigns[Id] = Written & ~Moved;
  }
  return Results;
}

void FunctionFlow::analyze(const FunctionGraph &Graph, const FunctionBody &Body,
                           const CallFacts *Known, va_t Entry) {
  Facts = Known;
  CallerEntry = Entry;
  Analyzing = &Body;
  Analyzed = false;
  EntryBlock = Graph.Entry;
  // Which transfers go to functions whose facts are still to come, asked
  // once for each.
  LaterBody = nullptr;
  if (Facts && Facts->Later) {
    LaterStatement.assign(Body.Statements.size(), 0);
    for (size_t I = 0; I < Body.Statements.size(); ++I)
      LaterStatement[I] = later(Body.Statements[I]);
    LaterBody = &Body;
  }
  // Every cell the function before this one gave a place, or found no
  // place for, starts again as unread.
  forgetCells();
  if (CellIndex.size() != Registers.CellCount) {
    CellIndex.resize(Registers.CellCount, Unread);
    WideIndex.resize(Registers.CellCount);
    ArgumentOf.resize(Registers.CellCount);
    forEachArgumentCell([&](uint32_t Bit, uint32_t Cell) {
      ArgumentOf[Cell] = static_cast<uint8_t>(Bit);
    });
  }
  uint64_t Results = collectCells(Graph, Body);
  // One without a place counts as read where the function starts. Where the
  // function names more than the masks have bits for, as one that works in
  // wide vector registers does, those that carry arguments, a result or its
  // address have the first: none of them is an argument for want of a bit.
  if (llvm::any_of(Overflowed,
                   [&](uint32_t Cell) { return carriesValue(Cell); })) {
    llvm::SmallVector<uint32_t, 24> First;
    for (const std::vector<uint32_t> *Named : {&Tracked, &Overflowed})
      llvm::copy_if(*Named, std::back_inserter(First),
                    [&](uint32_t Cell) { return carriesValue(Cell); });
    forgetCells();
    for (uint32_t Cell : First)
      track(Cell);
    Results = collectCells(Graph, Body);
  }

  const size_t Blocks = Graph.Blocks.size();
  // By block: the tracked cells that hold, where it ends, what a call left.
  // Most blocks of a function that call lose the same ones.
  const BlockBody *Asked = nullptr;
  uint64_t Answer = 0;
  auto LeftByCalls = [&](const BlockBody &B) {
    if (B.LastCall == NoStatement)
      return uint64_t(0);
    if (Asked && Asked->Lost == B.Lost && Asked->WideLost == B.WideLost)
      return Answer;
    Asked = &B;
    Answer = 0;
    for (unsigned I = 0; I < Tracked.size(); ++I)
      if (leftByCall(B, Tracked[I]))
        Answer |= uint64_t(1) << I;
    return Answer;
  };

  CallWrites.assign(Blocks, 0);
  Last.assign(Blocks, 0);
  for (uint32_t Id : Graph.Order) {
    CallWrites[Id] = LeftByCalls(Body.Blocks[Id]);
    Rebinds[Id] |= CallWrites[Id];
    bool Followed = false;
    Graph.forEachSuccessor(Graph.Blocks[Id],
                           [&](uint32_t) { Followed = true; });
    const llvm::ArrayRef<Statement> Statements =
        Body.statements(Body.Blocks[Id]);
    Last[Id] = !Followed && !(!Statements.empty() &&
                              Statements.back().hasUnknownSuccessor());
  }
  WrittenOut.assign(Blocks, 0);
  WrittenIn.assign(Blocks, 0);
  LostIn.assign(Blocks, ~uint64_t(0));
  LostOut.assign(Blocks, ~uint64_t(0));
  KeptIn.assign(Blocks, 0);
  KeptOut.assign(Blocks, 0);
  // Written on some path: forward, to a fixed point. A call writes the
  // cells its convention returns results in. While the facts of later
  // functions are to come, also the cells a path may have written or lost
  // to a call: a block that reads a cell no path changed reads what the
  // function was passed in it.
  const bool Later = Facts && Facts->Later;
  ChangedIn.assign(Later ? Blocks : 0, 0);
  ChangedOut.assign(Later ? Blocks : 0, 0);
  LeftSomeIn.assign(Later ? Blocks : 0, 0);
  LeftSomeOut.assign(Later ? Blocks : 0, 0);
  // Each forward fact depends only on predecessor outputs. Propagate
  // them together. The integer result may be unread on some path, but
  // the floating result normally has to be unread on every path. Keep
  // both facts for it: a join can mix a fresh result and a pass-through.
  auto StillUnread = [Later](uint8_t Use, bool In) {
    if (Later && (Use & ResultPastCall))
      return false;
    if (Use & ResultWritten)
      return !(Use & (ResultReadSince | ResultLeftOver));
    return !(Use & ResultLeftByCall) && In && !(Use & ResultReadFirst);
  };
  IntegerUnread.assign(Blocks, 0);
  FloatUnread.assign(Blocks, AllPaths);
  // A block that returns with zero in argument registers no call of its
  // own then reads cleared them, and the result cells it leaves zero in
  // with them.
  ClearedResults.assign(Blocks, 0);
  bool TakesRoomBack = false;
  for (uint32_t Id : Graph.Order) {
    const BlockBody &B = Body.Blocks[Id];
    const llvm::ArrayRef<Statement> Statements = Body.statements(B);
    if (Statements.empty() || Statements.back().Kind != StatementKind::Return)
      continue;
    unsigned Arguments = 0;
    uint8_t Zero = 0;
    for (const CellValue &C : Body.outs(B)) {
      // A vector register the function has in one cell is zero as a whole.
      if (Values.asConstant(C.V) != std::optional<uint64_t>(0) &&
          !(C.Cell == Registers.FloatResult && Values.isWideZero(C.V)))
        continue;
      if (C.Cell == Registers.IntegerResult)
        Zero |= IntegerResultCleared;
      else if (C.Cell == Registers.FloatResult)
        Zero |= FloatResultCleared;
      else if (llvm::is_contained(Registers.IntegerArguments, C.Cell))
        ++Arguments;
    }
    if (Arguments >= limits::kMinScrubbedArguments)
      ClearedResults[Id] = Zero;
    if (B.ResultUses[0] & ResultLeftOver) {
      ClearedResults[Id] |= IntegerResultLeftOver;
      TakesRoomBack = true;
    }
  }
  // Where a caller reads a result no way out hands back, what the pops left
  // is all there is.
  if (TakesRoomBack && ResultIsRead &&
      llvm::none_of(Graph.Order, [&](uint32_t Id) {
        const llvm::ArrayRef<Statement> Statements =
            Body.statements(Body.Blocks[Id]);
        if (!Last[Id] || Statements.empty())
          return false;
        const Statement &Way = Statements.back();
        return Way.Kind == StatementKind::Return
                   ? !(ClearedResults[Id] & IntegerResultLeftOver)
                   : Way.Kind != StatementKind::Stop;
      }))
    for (uint8_t &Cleared : ClearedResults)
      Cleared &= static_cast<uint8_t>(~IntegerResultLeftOver);
  SetIn.assign(Blocks, 0xffff);
  SetOut.assign(Blocks, 0xffff);
  UnreadIn.assign(Blocks, 0xffff);
  UnreadOut.assign(Blocks, 0xffff);
  InheritedIn.assign(Blocks, 0xffff);
  InheritedOut.assign(Blocks, 0xffff);
  const bool Shares = Registers.SharesArgumentPositions;
  HistoryIn.assign(Shares ? Blocks : 0, {0xff, 0, 0});
  HistoryOut.assign(Shares ? Blocks : 0, {0xff, 0, 0});
  propagate</*Forward=*/true>(Graph, [&](uint32_t Id) {
    const llvm::ArrayRef<uint32_t> Preds = Graph.preds(Graph.Blocks[Id]);
    const bool Root = Id == Graph.Entry || Preds.empty();
    uint64_t In = 0, Touched = 0, Kept = 0;
    uint64_t Lost = Root ? 0 : ~uint64_t(0);
    bool Integer = false, AnyFloat = false, EveryFloat = !Root;
    uint8_t Past = 0, Some = 0;
    uint16_t Set = Root ? 0 : 0xffff, Untouched = Set;
    // Where unwinding enters, a call lost them all.
    uint16_t Inherited = Graph.Blocks[Id].ExceptionEntry ? 0 : 0xffff;
    ArgumentHistory Since{static_cast<uint8_t>(Set), 0, 0};
    for (uint32_t Pred : Preds) {
      In |= WrittenOut[Pred];
      Lost &= LostOut[Pred];
      Kept |= KeptOut[Pred];
      if (Later) {
        Touched |= ChangedOut[Pred];
        Some |= LeftSomeOut[Pred];
      }
      Integer |= (IntegerUnread[Pred] & SomePath) != 0;
      Past |= IntegerUnread[Pred] & PastCall;
      AnyFloat |= (FloatUnread[Pred] & SomePath) != 0;
      EveryFloat &= (FloatUnread[Pred] & AllPaths) != 0;
      Set &= SetOut[Pred];
      Untouched &= UnreadOut[Pred];
      Inherited &= InheritedOut[Pred];
      if (Shares) {
        const ArgumentHistory &Before = HistoryOut[Pred];
        Since.Set &= Before.Set;
        Since.Used |= Before.Used;
        Since.Tested |= Before.Tested;
      }
    }
    WrittenIn[Id] = In;
    LostIn[Id] = Lost;
    SetIn[Id] = Set;
    UnreadIn[Id] = Untouched;
    InheritedIn[Id] = Inherited;
    // What the block the function starts with leaves is what the others
    // are asked about: it leaves every cell as that.
    const uint64_t Stays =
        Id == Graph.Entry ? ~uint64_t(0) : Kept & ~Rebinds[Id];
    KeptIn[Id] = Kept;

    // Only the outputs can affect a successor.
    const BlockBody &B = Body.Blocks[Id];
    const uint64_t Out = In | Writes[Id] | (CallWrites[Id] & Results);
    const uint64_t Left = (Lost & ~Writes[Id]) | (CallWrites[Id] & ~Results);
    if (Later && (B.ResultUses[0] & ResultPastCall))
      Past = PastCall;
    const uint8_t IntResult =
        (StillUnread(B.ResultUses[0], Integer) ? SomePath : 0) | Past;
    const uint8_t FloatResult =
        (StillUnread(B.ResultUses[1], AnyFloat) ? SomePath : 0) |
        (StillUnread(B.ResultUses[1], EveryFloat) ? AllPaths : 0);
    const uint16_t Assigned = (Set & ~B.ArgumentsLost) | B.ArgumentsSet;
    const uint16_t Fresh =
        (Untouched & B.ArgumentsUntouched) | B.ArgumentsUnreadOut;
    const uint16_t Stay = Inherited & ~(B.ArgumentsSet | B.ArgumentsLost);
    bool Changed = Out != WrittenOut[Id] || Left != LostOut[Id] ||
                   IntResult != IntegerUnread[Id] ||
                   FloatResult != FloatUnread[Id] || Assigned != SetOut[Id] ||
                   Fresh != UnreadOut[Id] || Stay != InheritedOut[Id] ||
                   Stays != KeptOut[Id];
    if (Shares) {
      HistoryIn[Id] = Since;
      const ArgumentHistory Now =
          B.LastCall != NoStatement ? B.SinceCall : B.SinceCall.after(Since);
      Changed |= Now != HistoryOut[Id];
      HistoryOut[Id] = Now;
    }
    WrittenOut[Id] = Out;
    LostOut[Id] = Left;
    KeptOut[Id] = Stays;
    IntegerUnread[Id] = IntResult;
    FloatUnread[Id] = FloatResult;
    SetOut[Id] = Assigned;
    UnreadOut[Id] = Fresh;
    InheritedOut[Id] = Stay;
    if (Later) {
      ChangedIn[Id] = Touched;
      const uint64_t Gone = Touched | Writes[Id] | CallWrites[Id];
      Changed |= Gone != ChangedOut[Id];
      ChangedOut[Id] = Gone;
      LeftSomeIn[Id] = Some;
      Some |= B.LeftSome;
      Changed |= Some != LeftSomeOut[Id];
      LeftSomeOut[Id] = Some;
    }
    return Changed;
  });

  // At a loop header x1 may be incoming on entry and left by a call
  // on the back edge. A merge with any explicit assignment must still
  // keep that argument, even if only one path wrote it. A call may
  // preserve a value it received once we know more about its body.
  SetOut.clear();
  if (Facts && !Facts->UnusedKernelArguments.empty() &&
      llvm::any_of(Body.Statements, [&](const Statement &S) {
        return S.A == NoValue && !S.ThroughSlot &&
               (S.ArgumentsInherited & 2u) && isAddressKey(S.Target) &&
               (Facts->UnusedKernelArguments.lookup({CallerEntry, S.Target}) &
                2u);
      })) {
    // The intersection above is complete. Reuse its scratch to track
    // whether any path can carry an explicit assignment to x1. Compute
    // each exit once per visit, even at a switch with many successors.
    auto &MaybeIn = SetOut;
    auto &MaybeOut = UnreadOut;
    MaybeIn.assign(Blocks, 0);
    MaybeOut.assign(Blocks, 0);
    propagate</*Forward=*/true>(Graph, [&](uint32_t Id) {
      uint16_t In = 0;
      for (uint32_t Pred : Graph.preds(Graph.Blocks[Id]))
        In |= MaybeOut[Pred];
      MaybeIn[Id] = In;
      const auto &B = Body.Blocks[Id];
      if (B.LastCall != NoStatement && (B.ArgumentsLost & 2u)) {
        const auto &Last = Body.Statements[B.LastCall];
        if (Last.A == NoValue && !Last.ThroughSlot &&
            isAddressKey(Last.Target) &&
            Facts->KernelSecondWrites.contains(Last.Target))
          return false;
      }
      uint16_t Out = In | B.ArgumentsSet;
      for (const Statement &S : Body.statements(B))
        Out |= S.ArgumentsWritten;
      Out &= 2u;
      return std::exchange(MaybeOut[Id], Out) != Out;
    });
  }

  // What the function before this one had in its place is none of its own.
  UnreadStore.clear();
  Revised = false;
  findResultCell(Graph, Body);
  analyzeResultSources(Graph, Body);
  if (StatedResult == Result::Integer)
    ResultBytes = StatedBytes;
  else if (StatedResult != Result::Unknown || ReturnsNothing)
    ResultBytes = 0;
  else
    ResultBytes =
        BytesFound ? BytesFound : lowResult(Graph, Body, /*AnyResult=*/false);
  // What is read, with every store taken to read what it stores; and once
  // more where that shows a store of an argument as the function was
  // passed it to be one nothing reads.
  UndemandedArguments = ArgumentsForLater = 0;
  for (bool Again = true; Again;) {
    computeLiveness(Graph, Body);
    Again =
        (Registers.PushesUnreadArguments || Registers.ListsStackArguments) &&
        !Body.OpaqueFloating && Body.Unknowns.empty() && UnreadStore.empty() &&
        findUnreadStores(Graph, Body);
  }
  // An argument whose incoming bytes nothing reads, as a register pair one
  // byte of which the function writes and reads, keeping the other, is
  // none.
  if (Registers.WritesArgumentBytes && EntryBlock != NoBlock &&
      !Body.OpaqueFloating && Body.Unknowns.empty()) {
    UndemandedArguments = undemandedArguments(Graph, Body, ArgumentsForLater);
    LiveIn[EntryBlock] &= ~UndemandedArguments;
  }
  if (Body.ChecksDivisions)
    leaveOutDivisionChecks(Graph, Body);
  Analyzed = true;
  // Where the facts of the functions of the image are still to come, what
  // the function passes one of them is read only where it takes it.
  deferLaterReads(Graph, Body);
}
