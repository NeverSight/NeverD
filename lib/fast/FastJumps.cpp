//===- FastJumps.cpp - Computed jumps of the fast route -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Classification of computed jumps: tables with a proven bound, and jumps
/// that leave the function with its frame given back.
///
//===----------------------------------------------------------------------===//

#include "FastJumps.h"

#include "FastImageBytes.h"

#include "neverd/fast/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <optional>

using namespace neverd;
using namespace neverd::fast;

namespace {

bool matchScaledIndex(const ValueGraph &Values, Value Address,
                      unsigned AddressBytes, unsigned Scale, Value &Index,
                      uint64_t &Table);

/// A table of indices between a guarded value and a jump table: where
/// most values share a few cases, compilers keep an entry of a byte or two
/// for each value, which picks its case's entry in the jump table.
struct IndexTable {
  /// The value that picks an entry, where the entries start and how wide
  /// one is.
  Value Index = NoValue;
  uint64_t Table = 0;
  unsigned EntryBytes = 0;
};

/// \p V as an entry of a table of indices, widened with zeros: a load of
/// one or two bytes at Table + Index * EntryBytes.
bool matchIndexTable(const ValueGraph &Values, unsigned AddressBytes, Value V,
                     IndexTable &Out) {
  const ValueNode *N = &Values.node(V);
  bool Widened = false;
  while (N->Kind == ValueKind::Operation && N->Opcode == NdOp::INT_ZEXT) {
    N = &Values.node(N->A);
    Widened = true;
  }
  if (!Widened || N->Kind != ValueKind::Load || N->Aux != 0 ||
      (N->Size != 1 && N->Size != 2))
    return false;
  const unsigned EntryBytes = N->Size;
  if (!matchScaledIndex(Values, N->A, AddressBytes, EntryBytes, Out.Index,
                        Out.Table))
    return false;
  Out.EntryBytes = EntryBytes;
  return true;
}

class Resolver {
public:
  Resolver(const BinaryImage &Image, const RegisterModel &Registers,
           const ImageNames &Names, const FunctionGraph &Graph,
           const FunctionBody &Body, ValueGraph &Values, va_t FunctionEntry,
           const CallFacts *Facts)
      : Image(Image), Registers(Registers), Names(Names), Graph(Graph),
        Body(Body), Values(Values), FunctionEntry(FunctionEntry), Facts(Facts) {
  }

  void resolve(uint32_t Index, ResolvedJump &Jump);

private:
  /// What register cell \p Cell holds where \p Block ends, in the values of
  /// that block.
  Value atEnd(uint32_t Block, uint32_t Cell);
  /// \p V, a value of block \p Of, in the values of its one predecessor
  /// \p Pred; NoValue when it has no such form.
  Value pullBack(Value V, uint32_t Of, uint32_t Pred, unsigned Depth);
  /// What \p Block stored whole in the frame slot of \p Size bytes at
  /// \p Offset before memory stood as it does under \p Order, with no
  /// statement after that store that the route takes to change the frame:
  /// the rule by which a block reads back its own slots. NoValue when it
  /// stored nothing there so.
  Value storedBy(uint32_t Block, int64_t Offset, unsigned Size,
                 uint32_t Order) const;
  /// The largest value \p Index, a value of \p Block, can have where the
  /// block's end is reached.
  std::optional<uint64_t> boundOf(Value Index, uint32_t Block);
  std::optional<uint64_t> boundByForm(Value V, unsigned Depth);
  /// The largest value \p Index can be where every value it is carried
  /// from is a constant or what a function returns that only returns
  /// constants, as a compiler that knows a callee's results leaves a table
  /// of them unguarded.
  std::optional<uint64_t> boundBySources(Value Index);
  /// The blocks and registers isCalleePointer has gone back through.
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 8> CalleePath;
  /// The bound on \p Index that \p Condition holding, or failing, gives.
  std::optional<uint64_t> boundFrom(Value Condition, bool Holds, Value Index);
  /// A branch on the way to a jump table, and whether its condition holds
  /// on that way.
  struct Guard {
    Value Condition;
    bool Holds;
    /// Whether it tests something the index comes from: then the table is
    /// not read until the test is, as it might be the tighter bound. A test
    /// of other values is carried back too, in case the index comes to be
    /// among them where both are copies of one value, but it holds nothing
    /// up.
    bool OfIndex;
  };
  /// Whether \p Test is understood as a guard of \p Index: it bounds it,
  /// tightening \p Best, rules out one value, adding it to \p Excluded, or
  /// bounds nothing, as a test of equality or one of order between two
  /// values neither of which is a number. A test of order against a number
  /// not read is not: it might be the tighter bound.
  bool readGuard(const Guard &Test, Value Index, std::optional<uint64_t> &Best,
                 llvm::SmallVectorImpl<uint64_t> &Excluded);
  /// A block on the way back from a jump table, and its index there.
  struct Passed {
    uint32_t Block;
    Value Index;
    bool operator==(const Passed &Other) const {
      return Block == Other.Block && Index == Other.Index;
    }
  };
  /// The bound the guards on every way into \p Block give \p Index, a value
  /// of the block: the largest any of them lets through. \p Pending are the
  /// tests of the index not read yet, \p Best and \p Excluded what those
  /// read so far give, \p Path the blocks gone back through to this one.
  std::optional<uint64_t> guardsBack(Value Index, uint32_t Block,
                                     llvm::SmallVector<Guard, 4> Pending,
                                     std::optional<uint64_t> Best,
                                     llvm::SmallVector<uint64_t, 4> Excluded,
                                     llvm::SmallVectorImpl<Passed> &Path,
                                     unsigned &Budget);
  /// The registers, reads and results \p V is computed from.
  void leavesOf(Value V, llvm::SmallVectorImpl<Value> &Leaves, unsigned Depth);
  /// The \p Bytes of a table's entry at \p At that is an offset, read from
  /// memory that is read-only once the image is loaded and that the loader
  /// relocates nothing in.
  std::optional<uint64_t> offsetEntry(va_t At, unsigned Bytes) const;
  /// Whether \p V, a value of \p Block, can only be the address of code
  /// outside the function: something a call returned, a pointer read from
  /// memory at an address no index scales, a register as the function
  /// received it, or one of these carried here from every predecessor.
  /// Arithmetic that makes an address is what a jump table does.
  bool isCalleePointer(Value V, uint32_t Block, unsigned Depth);
  bool scalesIndex(Value V, unsigned Depth);

  const BinaryImage &Image;
  const RegisterModel &Registers;
  const ImageNames &Names;
  const FunctionGraph &Graph;
  const FunctionBody &Body;
  ValueGraph &Values;
  va_t FunctionEntry;
  const CallFacts *Facts;
  llvm::DenseMap<Value, Value> Memo;
};

/// What register cell \p Cell holds where \p Block ends, in the values of
/// that block.
Value cellAtEnd(const RegisterModel &Registers, const FunctionBody &Body,
                ValueGraph &Values, uint32_t Block, uint32_t Cell) {
  const BlockBody &B = Body.Blocks[Block];
  for (const CellValue &Out : Body.outs(B))
    if (Out.Cell == Cell)
      return Out.V;
  const unsigned Width = Registers.cellBytes(Cell);
  if (Cell < 64 ? (B.Lost >> Cell) & 1
                : B.WideLost && !Registers.CallPreserved[Cell]) {
    // What a call of the block left there.
    const uint32_t Results[3] = {Registers.IntegerResult,
                                 Registers.IntegerResultHigh,
                                 Registers.FloatResult};
    for (unsigned K = 0; K < 3; ++K)
      if (Cell == Results[K] && B.ResultOf[K] != NoStatement)
        return Values.result(B.ResultOf[K], K, Width);
    return Values.clobbered(B.LastCall, Cell, Width);
  }
  for (const CellValue &Fact : Body.known(B))
    if (Fact.Cell == Cell)
      return Fact.V;
  return Values.entry(Cell, Block, Width);
}

Value Resolver::atEnd(uint32_t Block, uint32_t Cell) {
  return cellAtEnd(Registers, Body, Values, Block, Cell);
}

Value Resolver::storedBy(uint32_t Block, int64_t Offset, unsigned Size,
                         uint32_t Order) const {
  Value Stored = NoValue;
  for (const Statement &S : Body.statements(Body.Blocks[Block])) {
    // A statement read under this order or a later one had not run yet.
    if (S.Order >= Order)
      break;
    if (!S.ChangesMemory)
      continue;
    if (S.Kind == StatementKind::Store && S.Space == 0 && Values.isStack(S.A)) {
      const int64_t At = Values.stackOffset(S.A);
      if (At == Offset && S.Size == Size)
        Stored = S.B;
      else if (At < Offset + int64_t(Size) && Offset < At + int64_t(S.Size))
        Stored = NoValue;
      continue;
    }
    // A call, or a store somewhere else, may have written the slot.
    Stored = NoValue;
  }
  return Stored;
}

Value Resolver::pullBack(Value V, uint32_t Of, uint32_t Pred, unsigned Depth) {
  if (Depth > fast::limits::kMaxGuardExpressionDepth)
    return NoValue;
  if (const auto Done = Memo.find(V); Done != Memo.end())
    return Done->second;
  const ValueNode N = Values.node(V);
  Value Result = NoValue;
  switch (N.Kind) {
  case ValueKind::None:
    break;
  case ValueKind::Constant:
  case ValueKind::Stack:
  case ValueKind::Result:
  case ValueKind::Clobbered:
    Result = V;
    break;
  case ValueKind::Entry:
    if (N.B == Of)
      Result = atEnd(Pred, N.A);
    break;
  case ValueKind::Load:
    if (const Value Address = pullBack(N.A, Of, Pred, Depth + 1)) {
      // A frame slot the predecessor stored to holds what it stored there.
      if (N.Aux == 0 && Values.isStack(Address))
        if (const Value Stored =
                storedBy(Pred, Values.stackOffset(Address), N.Size, N.B)) {
          Result = Stored;
          break;
        }
      // The same memory order names the same memory in either block.
      Result = Values.load(Address, N.B, N.Size, N.Aux);
    }
    break;
  case ValueKind::Piece: {
    const Value Old = pullBack(N.A, Of, Pred, Depth + 1);
    const Value New = pullBack(N.B, Of, Pred, Depth + 1);
    if (Old != NoValue && New != NoValue)
      Result = Values.piece(Old, New, N.C);
    break;
  }
  case ValueKind::Operation: {
    Value In[3] = {N.A, N.B, N.C};
    bool Ok = true;
    for (Value &Operand : In)
      if (Operand != NoValue &&
          (Operand = pullBack(Operand, Of, Pred, Depth + 1)) == NoValue)
        Ok = false;
    if (Ok)
      Result = Values.operation(N.Opcode, N.Size, In[0], In[1], In[2]);
    break;
  }
  }
  Memo[V] = Result;
  return Result;
}

std::optional<uint64_t> Resolver::boundByForm(Value V, unsigned Depth) {
  if (Depth > 4)
    return std::nullopt;
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Operation)
    return std::nullopt;
  // A mask bounds what it lets through; widening with zeros changes no
  // value.
  if (N.Opcode == NdOp::INT_AND)
    if (const std::optional<uint64_t> Mask = Values.asConstant(N.B))
      return Mask;
  if (N.Opcode == NdOp::INT_ZEXT)
    return boundByForm(N.A, Depth + 1);
  // A choice is no larger than the larger value it chooses from, each as
  // it is where it is chosen: a clamp to the last case makes it so.
  if (N.Opcode == NdOp::SELECT && N.B != NoValue && N.C != NoValue) {
    const auto Either = [&](Value Arm, bool Chosen) {
      if (const std::optional<uint64_t> Bits = Values.asConstant(Arm))
        return Bits;
      if (const std::optional<uint64_t> Bound = boundFrom(N.A, Chosen, Arm))
        return Bound;
      return boundByForm(Arm, Depth + 1);
    };
    const std::optional<uint64_t> First = Either(N.B, true);
    const std::optional<uint64_t> Second =
        First ? Either(N.C, false) : std::nullopt;
    if (First && Second)
      return std::max(*First, *Second);
  }
  return std::nullopt;
}

std::optional<uint64_t> Resolver::boundFrom(Value Condition, bool Holds,
                                            Value Index) {
  const ValueNode &C = Values.node(Condition);
  if (C.Kind != ValueKind::Operation ||
      (C.Opcode != NdOp::INT_LESS && C.Opcode != NdOp::INT_LESSEQUAL))
    return std::nullopt;
  // The index, and what it widens with zeros, have the same value. What
  // it widens with its sign has it too wherever the test leaves the sign
  // clear: a bound below the sign's weight does.
  Value Narrow = Index;
  while (Values.isOperation(Narrow, NdOp::INT_ZEXT))
    Narrow = Values.node(Narrow).A;
  const unsigned NarrowBits = Values.node(Narrow).Size * 8;
  const uint64_t SignWeight = uint64_t(1) << (NarrowBits - 1);
  // The index may be the low bytes of a wider value, or the bits a mask of
  // its low bits keeps, which it equals while that value fits in them.
  Value Whole = NoValue;
  unsigned WholeFits = NarrowBits;
  if (Values.isOperation(Narrow, NdOp::SUBBYTES) &&
      Values.asConstant(Values.node(Narrow).B) == std::optional<uint64_t>(0)) {
    Whole = Values.node(Narrow).A;
  } else if (Values.isOperation(Narrow, NdOp::INT_AND)) {
    const std::optional<uint64_t> Mask =
        Values.asConstant(Values.node(Narrow).B);
    if (Mask && *Mask && !(*Mask & (*Mask + 1))) {
      Whole = Values.node(Narrow).A;
      WholeFits = static_cast<unsigned>(llvm::popcount(*Mask));
    }
  }
  // The index may also be what the test reads widened with its sign,
  // which it equals wherever the test leaves that value's sign clear.
  Value Unwidened = NoValue;
  uint64_t UnwidenedSignWeight = 0;
  if (Values.isOperation(Narrow, NdOp::INT_SEXT)) {
    Unwidened = Values.node(Narrow).A;
    UnwidenedSignWeight = uint64_t(1) << (Values.node(Unwidened).Size * 8 - 1);
    while (Values.isOperation(Unwidened, NdOp::INT_ZEXT))
      Unwidened = Values.node(Unwidened).A;
  }
  enum { Other, Same, Signed, Wider, Unsigned };
  // The low bytes of an index its form bounds below their weight, widened
  // either way, are the index: a test of the low word of a register whose
  // byte a mask keeps tests that byte, and a test of the low byte of a
  // count of bits tests the count, which is no larger than the bits counted.
  std::optional<uint64_t> Fits = boundByForm(Narrow, 0);
  if (!Fits && (Values.isOperation(Narrow, NdOp::POPCOUNT) ||
                Values.isOperation(Narrow, NdOp::LZCOUNT)))
    Fits = uint64_t(Values.node(Values.node(Narrow).A).Size) * 8;
  const auto LowOfIndex = [&](Value V, bool Signs) {
    const unsigned Bytes = Values.node(V).Size;
    if (!Fits || Bytes >= Values.node(Narrow).Size ||
        *Fits >= uint64_t(1) << (Bytes * 8 - (Signs ? 1 : 0)))
      return false;
    return V == Values.bytes(Narrow, 0, Bytes);
  };
  auto Is = [&](Value V) {
    if (Whole != NoValue && V == Whole)
      return Wider;
    while (Values.isOperation(V, NdOp::INT_ZEXT))
      V = Values.node(V).A;
    if (V == Narrow || LowOfIndex(V, false))
      return Same;
    if (Unwidened != NoValue && V == Unwidened)
      return Unsigned;
    if (!Values.isOperation(V, NdOp::INT_SEXT))
      return Other;
    V = Values.node(V).A;
    while (Values.isOperation(V, NdOp::INT_ZEXT))
      V = Values.node(V).A;
    if (LowOfIndex(V, true))
      return Same;
    return V == Narrow ? Signed : Other;
  };
  const bool Strict = C.Opcode == NdOp::INT_LESS;
  const std::optional<uint64_t> Left = Values.asConstant(C.A);
  const std::optional<uint64_t> Right = Values.asConstant(C.B);
  std::optional<uint64_t> Bound;
  int Tested = Other;
  // index < K or index <= K holds; K < index or K <= index fails.
  if (Holds && Right && (Tested = Is(C.A)) != Other && (!Strict || *Right != 0))
    Bound = Strict ? *Right - 1 : *Right;
  else if (!Holds && Left && (Tested = Is(C.B)) != Other &&
           (Strict || *Left != 0))
    Bound = Strict ? *Left : *Left - 1;
  if (Bound && Tested == Signed && *Bound >= SignWeight)
    return std::nullopt;
  if (Bound && Tested == Unsigned && *Bound >= UnwidenedSignWeight)
    return std::nullopt;
  if (Bound && Tested == Wider && WholeFits < 64 &&
      *Bound >= uint64_t(1) << WholeFits)
    return std::nullopt;
  // An index made by shifting a value right by a number is bounded by what
  // bounds that value, shifted alike: a compiler may test the value before
  // the shift that makes the index.
  if (!Bound && Tested == Other &&
      Values.isOperation(Narrow, NdOp::INT_RIGHT)) {
    const ValueNode &Shift = Values.node(Narrow);
    const std::optional<uint64_t> By = Values.asConstant(Shift.B);
    if (By && *By < NarrowBits)
      if (const std::optional<uint64_t> Before =
              boundFrom(Condition, Holds, Shift.A))
        return *Before >> *By;
  }
  return Bound;
}

void Resolver::leavesOf(Value V, llvm::SmallVectorImpl<Value> &Leaves,
                        unsigned Depth) {
  if (Depth > fast::limits::kMaxGuardExpressionDepth)
    return;
  const ValueNode &N = Values.node(V);
  switch (N.Kind) {
  case ValueKind::Entry:
  case ValueKind::Result:
  case ValueKind::Clobbered:
    Leaves.push_back(V);
    break;
  case ValueKind::Load:
    Leaves.push_back(V);
    leavesOf(N.A, Leaves, Depth + 1);
    break;
  case ValueKind::Piece:
    leavesOf(N.A, Leaves, Depth + 1);
    leavesOf(N.B, Leaves, Depth + 1);
    break;
  case ValueKind::Operation:
    leavesOf(N.A, Leaves, Depth + 1);
    if (N.B != NoValue)
      leavesOf(N.B, Leaves, Depth + 1);
    if (N.C != NoValue)
      leavesOf(N.C, Leaves, Depth + 1);
    break;
  default:
    break;
  }
}

std::optional<uint64_t> Resolver::boundOf(Value Index, uint32_t Block) {
  // The guards on the ways in may let through less than the index's form
  // does, as a test of a masked value does, and the table holds no more
  // than both let through. The form alone bounds a table no guard search
  // bounds; a mask too wide to bound a table, as one that keeps a
  // register's low word, leaves a guard to.
  const std::optional<uint64_t> ByForm = boundByForm(Index, 0);
  unsigned Budget = fast::limits::kMaxGuardSteps;
  llvm::SmallVector<Passed, 8> Path;
  const std::optional<uint64_t> ByGuards =
      guardsBack(Index, Block, {}, ByForm, {}, Path, Budget);
  if (!ByGuards && ByForm && *ByForm < fast::limits::kMaxJumpTableEntries)
    return ByForm;
  if (!ByGuards)
    return boundBySources(Index);
  return ByGuards;
}

std::optional<uint64_t> Resolver::boundBySources(Value Index) {
  llvm::SmallVector<uint64_t, 8> Constants;
  llvm::SmallVector<uint32_t, 4> Calls;
  unsigned Narrowest = 8, NarrowestSigned = 8;
  if (!sourcesOf(Registers, Graph, Body, Values, Index, Constants, Calls,
                 Narrowest, NarrowestSigned))
    return std::nullopt;
  uint64_t Largest = 0;
  for (uint64_t Constant : Constants)
    Largest = std::max(Largest, Constant);
  for (uint32_t Call : Calls) {
    if (!Facts)
      return std::nullopt;
    const va_t Target = Body.Statements[Call].Target;
    if (Facts->Dependencies)
      Facts->Dependencies->Functions.insert(Target);
    const auto Known = Facts->ResultBounds.find(Target);
    if (Known == Facts->ResultBounds.end())
      return std::nullopt;
    Largest = std::max(Largest, Known->second);
  }
  if (!sourcesFit(Largest, Narrowest, NarrowestSigned))
    return std::nullopt;
  return Largest;
}

bool Resolver::readGuard(const Guard &Test, Value Index,
                         std::optional<uint64_t> &Best,
                         llvm::SmallVectorImpl<uint64_t> &Excluded) {
  const auto Tighten = [&](std::optional<uint64_t> Bound) {
    if (Bound)
      Best = Best ? std::min(*Best, *Bound) : *Bound;
    return Bound.has_value();
  };
  if (Tighten(boundFrom(Test.Condition, Test.Holds, Index)))
    return true;
  const ValueNode &C = Values.node(Test.Condition);
  if (C.Kind != ValueKind::Operation)
    return false;
  // A test of order between values neither of which is a number, as a
  // check of an index against a length: a table's bound is a number.
  if (C.Opcode == NdOp::INT_LESS || C.Opcode == NdOp::INT_LESSEQUAL ||
      C.Opcode == NdOp::INT_SLESS || C.Opcode == NdOp::INT_SLESSEQUAL)
    return !Values.asConstant(C.A) && !Values.asConstant(C.B);
  if (C.Opcode != NdOp::INT_EQUAL && C.Opcode != NdOp::INT_NOTEQUAL)
    return false;
  // Equality and its opposite: compilers bound a table's index by order,
  // so neither is the tighter bound where it does not bound the index.
  const bool Equal = (C.Opcode == NdOp::INT_EQUAL) == Test.Holds;
  Value Side = C.A;
  std::optional<uint64_t> K = Values.asConstant(C.B);
  if (!K && (K = Values.asConstant(C.A)))
    Side = C.B;
  if (!K)
    return true;
  const unsigned Bytes = Values.node(Side).Size;
  const uint64_t Mask =
      Bytes >= 8 ? ~uint64_t(0) : (uint64_t(1) << (Bytes * 8)) - 1;
  // What bounds Value at Most, read as a test of order.
  const auto AtMost = [&](Value V, uint64_t Most) {
    return boundFrom(Values.operation(NdOp::INT_LESSEQUAL, 1, V,
                                      Values.constant(Most & Mask, Bytes)),
                     true, Index);
  };
  if (!Equal) {
    // A value the index is not.
    if (const ValueNode &S = Values.node(Side);
        S.Kind != ValueKind::Operation || S.Opcode != NdOp::INT_AND)
      if (AtMost(Side, *K) == std::optional<uint64_t>(*K))
        Excluded.push_back(*K);
    return true;
  }
  if (Tighten(AtMost(Side, *K)))
    return true;
  const ValueNode &S = Values.node(Side);
  if (S.Kind != ValueKind::Operation)
    return true;
  // Bits a mask keeps all clear: the value is no larger than the rest.
  if (S.Opcode == NdOp::INT_AND && *K == 0)
    if (const std::optional<uint64_t> Kept = Values.asConstant(S.B)) {
      Tighten(AtMost(S.A, ~*Kept));
      return true;
    }
  // A choice equal to K: either way it chose, as that way bounds the index.
  if (S.Opcode == NdOp::SELECT && S.B != NoValue && S.C != NoValue) {
    std::optional<uint64_t> Largest;
    for (const bool Chosen : {true, false}) {
      const Value Arm = Chosen ? S.B : S.C;
      std::optional<uint64_t> Bound;
      if (const std::optional<uint64_t> Bits = Values.asConstant(Arm)) {
        // That way gives K only where it chooses K, which its condition
        // then bounds.
        if ((*Bits & Mask) != (*K & Mask))
          continue;
        Bound = boundFrom(S.A, Chosen, Index);
      } else {
        Bound = AtMost(Arm, *K);
        // The index moved by a constant, equal to K.
        const ValueNode &M = Values.node(Arm);
        if (!Bound && M.Kind == ValueKind::Operation &&
            (M.Opcode == NdOp::INT_ADD || M.Opcode == NdOp::INT_SUB))
          if (const std::optional<uint64_t> By = Values.asConstant(M.B))
            Bound =
                AtMost(M.A, M.Opcode == NdOp::INT_ADD ? *K - *By : *K + *By);
      }
      if (!Bound)
        return true;
      Largest = Largest ? std::max(*Largest, *Bound) : *Bound;
    }
    Tighten(Largest);
  }
  return true;
}

std::optional<uint64_t> Resolver::guardsBack(
    Value Index, uint32_t Block, llvm::SmallVector<Guard, 4> Pending,
    std::optional<uint64_t> Best, llvm::SmallVector<uint64_t, 4> Excluded,
    llvm::SmallVectorImpl<Passed> &Path, unsigned &Budget) {
  // Each branch passed on the way back either bounds the index, or tests
  // something the index does not come from, or is carried further back
  // until the block before shows which: a test of the index that is not
  // understood might be the tighter one, and a table read past its end
  // names code that is not its cases. Every way into a block that several
  // lead to must bound it, and a bound too large for a table is none.
  const fast::Block &G = Graph.Blocks[Block];
  if (G.PredCount == 0 || Path.size() >= fast::limits::kMaxGuardChain)
    return std::nullopt;
  Path.push_back({Block, Index});
  const auto Leave = llvm::scope_exit([&] { Path.pop_back(); });
  std::optional<uint64_t> Largest;
  for (uint32_t K = 0; K < G.PredCount; ++K) {
    if (Budget == 0)
      return std::nullopt;
    --Budget;
    const uint32_t Pred = Graph.Preds[G.FirstPred + K];
    const BlockBody &P = Body.Blocks[Pred];
    if (!P.Evaluated || Pred == Block)
      return std::nullopt;
    Memo.clear();
    const Value Back = pullBack(Index, Block, Pred, 0);
    if (Back == NoValue)
      return std::nullopt;
    // A way that comes back around a loop to a block already passed, with
    // the index the same there, lets through no more than that block's
    // other ways do: it adds nothing.
    if (llvm::is_contained(Path, Passed{Pred, Back}))
      continue;
    llvm::SmallVector<Guard, 4> Tests;
    for (const Guard &Carried : Pending) {
      const Value Before = pullBack(Carried.Condition, Block, Pred, 0);
      if (Before != NoValue)
        Tests.push_back({Before, Carried.Holds, Carried.OfIndex});
      else if (Carried.OfIndex)
        return std::nullopt;
    }
    const size_t Fresh = Tests.size();
    const llvm::ArrayRef<Statement> Statements = Body.statements(P);
    if (!Statements.empty() && Statements.back().Kind == StatementKind::Branch)
      Tests.push_back(
          {Statements.back().A, Graph.Blocks[Pred].Taken == Block, false});
    std::optional<uint64_t> Bound = Best;
    llvm::SmallVector<uint64_t, 4> Ruled(Excluded.begin(), Excluded.end());
    if (const std::optional<uint64_t> ByForm = boundByForm(Back, 0))
      Bound = Bound ? std::min(*Bound, *ByForm) : *ByForm;
    llvm::SmallVector<Value, 8> Leaves, Tested;
    leavesOf(Back, Leaves, 0);
    llvm::SmallVector<Guard, 4> Still;
    bool Open = false;
    for (size_t T = 0; T < Tests.size(); ++T) {
      Guard Test = Tests[T];
      if (readGuard(Test, Back, Bound, Ruled))
        continue;
      if (T >= Fresh) {
        Tested.clear();
        leavesOf(Test.Condition, Tested, 0);
        Test.OfIndex = llvm::any_of(Tested, [&](Value Leaf) {
          return llvm::is_contained(Leaves, Leaf);
        });
      }
      Open |= Test.OfIndex;
      Still.push_back(Test);
    }
    if (!Bound || *Bound >= fast::limits::kMaxJumpTableEntries || Open)
      Bound = guardsBack(Back, Pred, Still, Bound, Ruled, Path, Budget);
    if (!Bound)
      return std::nullopt;
    // Values ruled out at the top of the bound lower it.
    while (*Bound && llvm::is_contained(Ruled, *Bound))
      --*Bound;
    Largest = Largest ? std::max(*Largest, *Bound) : *Bound;
  }
  // Every way came back around a loop: none lets a value through.
  return Largest ? Largest : std::optional<uint64_t>(0);
}

bool Resolver::scalesIndex(Value V, unsigned Depth) {
  if (Depth > fast::limits::kMaxGuardExpressionDepth)
    return true;
  const ValueNode &N = Values.node(V);
  switch (N.Kind) {
  case ValueKind::Load:
    return scalesIndex(N.A, Depth + 1);
  case ValueKind::Piece:
    return scalesIndex(N.A, Depth + 1) || scalesIndex(N.B, Depth + 1);
  case ValueKind::Operation:
    if (N.Opcode == NdOp::INT_MULT || N.Opcode == NdOp::INT_LEFT)
      return true;
    return scalesIndex(N.A, Depth + 1) ||
           (N.B != NoValue && scalesIndex(N.B, Depth + 1)) ||
           (N.C != NoValue && scalesIndex(N.C, Depth + 1));
  default:
    return false;
  }
}

std::optional<uint64_t> Resolver::offsetEntry(va_t At, unsigned Bytes) const {
  if (!Names.ReadsOwnTables) {
    if (const std::optional<uint64_t> Entry =
            readImmutableImageScalar(Image, At, Bytes))
      return Entry;
    // A table the machine keeps among the code that jumps through it.
    if (Registers.ReadsLiteralsAmongCode)
      return unrelocatedBytes(Image, Names.RelocatedAt, At, Bytes,
                              /*AmongCode=*/true);
    return std::nullopt;
  }
  // The loader's reader does not take this image's machine.
  return unrelocatedBytes(Image, Names.RelocatedAt, At, Bytes);
}

bool Resolver::isCalleePointer(Value V, uint32_t Block, unsigned Depth) {
  if (Depth > fast::limits::kMaxCalleePointerChain)
    return false;
  const ValueNode N = Values.node(V);
  switch (N.Kind) {
  case ValueKind::Result:
    return true;
  case ValueKind::Constant:
    // The address of another function.
    return Values.constantBits(V) != FunctionEntry &&
           Names.functionAt(Values.constantBits(V));
  case ValueKind::Load: {
    if (N.Aux != 0 || scalesIndex(N.A, 0))
      return false;
    const std::optional<uint64_t> Slot = Values.asConstant(N.A);
    if (!Slot)
      return true;
    // A fixed slot: an import's, one the program can change, or one that
    // holds another function's address for good.
    if (Names.importAt(*Slot) ||
        !Image.readOnlyAfterRelocations(*Slot, Registers.AddressBytes))
      return true;
    const std::optional<va_t> Fixed =
        readImmutableImageCodePointer(Image, *Slot);
    return Fixed && *Fixed != FunctionEntry && Names.Functions.count(*Fixed);
  }
  case ValueKind::Entry: {
    if (N.B != Block)
      return false;
    if (Block == Graph.Entry)
      return true;
    const fast::Block &G = Graph.Blocks[Block];
    if (G.PredCount == 0 || G.ExceptionEntry)
      return false;
    // A way that comes back around a loop to a register already passed,
    // which the loop leaves alone, brings back what the loop's other ways
    // bring: it adds nothing.
    CalleePath.emplace_back(Block, N.A);
    bool Holds = true;
    for (uint32_t Pred : Graph.preds(G)) {
      if (!Body.Blocks[Pred].Evaluated) {
        Holds = false;
        break;
      }
      const Value Before = atEnd(Pred, N.A);
      const ValueNode &W = Values.node(Before);
      if (W.Kind == ValueKind::Entry &&
          llvm::is_contained(CalleePath, std::make_pair(W.B, W.A)))
        continue;
      if (!isCalleePointer(Before, Pred, Depth + 1)) {
        Holds = false;
        break;
      }
    }
    CalleePath.pop_back();
    return Holds;
  }
  default:
    return false;
  }
}

void Resolver::resolve(uint32_t Index, ResolvedJump &Jump) {
  const Statement &S = Body.Statements[Index];
  Jump.Statement = Index;
  Jump.Kind = JumpKind::Unresolved;
  const llvm::ArrayRef<Value> Operands = Body.operands(S);
  // The jump leaves the function only with the stack pointer where the
  // caller's call left it: the return address on top. The words it passes
  // on the stack, where it lists any, follow the stack pointer.
  const Value StackPointer =
      Operands.size() > S.StackArguments
          ? Operands[Operands.size() - S.StackArguments - 1]
          : NoValue;
  const bool FrameGivenBack = StackPointer != NoValue &&
                              Values.isStack(StackPointer) &&
                              Values.stackOffset(StackPointer) == 0;

  if (S.A == NoValue) {
    // Through a slot at a constant address.
    if (!FrameGivenBack) {
      Jump.Why = "it jumps through a slot with its frame still in place";
      return;
    }
    if (!Names.importAt(S.Target) &&
        Image.readOnlyAfterRelocations(S.Target, Registers.AddressBytes)) {
      const std::optional<va_t> Fixed =
          readImmutableImageCodePointer(Image, S.Target);
      if (!Fixed || *Fixed == FunctionEntry || !Names.Functions.count(*Fixed)) {
        Jump.Why = "the slot it jumps through holds no other function's "
                   "address";
        return;
      }
    }
    Jump.Kind = JumpKind::Tail;
    return;
  }

  // The address it goes to, without a mask the machine applies anyway.
  const Value Destination = jumpTarget(Values, Registers, S.A);
  JumpTableShape Shape;
  if (Registers.MatchJumpTable &&
      Registers.MatchJumpTable(Values, Registers.AddressBytes, Destination,
                               Shape)) {

    std::optional<uint64_t> Bound = boundOf(Shape.Index, S.Block);
    // An entry of a table of indices that no guard bounds is what the
    // value that picks it makes it: each value the guard on that one lets
    // through has its case, through both tables.
    IndexTable Indices;
    if (!Bound &&
        matchIndexTable(Values, Registers.AddressBytes, Shape.Index, Indices))
      Bound = boundOf(Indices.Index, S.Block);
    if (!Bound) {
      Jump.Why = "no guard bounds the index of its jump table";
      return;
    }
    if (*Bound >= fast::limits::kMaxJumpTableEntries) {
      Jump.Why = "its jump table would have more than " +
                 std::to_string(fast::limits::kMaxJumpTableEntries) +
                 " entries";
      return;
    }
    Jump.Targets.reserve(*Bound + 1);
    for (uint64_t I = 0; I <= *Bound; ++I) {
      uint64_t Entry = I;
      if (Indices.Index != NoValue) {
        const va_t From = Indices.Table + I * Indices.EntryBytes;
        const std::optional<uint64_t> Picked =
            offsetEntry(From, Indices.EntryBytes);
        if (!Picked) {
          Jump.Targets.clear();
          Jump.Why = "an entry of the indices into its jump table at 0x" +
                     llvm::utohexstr(From) +
                     " is not in memory that is read-only once loaded";
          return;
        }
        Entry = *Picked;
      }
      const va_t At = Shape.Table + Entry * Shape.EntryBytes;
      std::optional<uint64_t> Target;
      if (Shape.Entries == JumpTableShape::Entry::Address) {
        // PE DIR64 entries may name cases inside the current function.
        // The ordinary code-pointer reader authenticates callable entries.
        size_t Work = 0;
        if (Image.Format == BinaryFormat::COFF && Registers.AddressBytes == 8) {
          Target = readImmutablePE64JumpTableTarget(Image, At);
        } else if (const std::optional<va_t> Pointer =
                       readImmutableImageCodePointer(Image, At)) {
          Target = *Pointer;
        } else if (const std::optional<va_t> Case =
                       readImmutablePE32JumpTableTarget(
                           Image, At, Work,
                           fast::limits::kMaxTableEntryReadWork)) {
          Target = *Case;
        } else if (const std::optional<uint64_t> Settled = settledAddress(
                       Image, Names.RelocatedAt, Names.RelativeAt, At,
                       Registers.AddressBytes)) {
          // The loader's reader takes no ELF image: the entry is the
          // address its slot holds for good, which has to be one of code.
          if (!Image.isCodeRange(*Settled, 1)) {
            Jump.Targets.clear();
            Jump.Why = "the entry of its jump table at 0x" +
                       llvm::utohexstr(At) + " is no address of code";
            return;
          }
          Target = *Settled;
        }
      } else if (const std::optional<uint64_t> Entry =
                     offsetEntry(At, Shape.EntryBytes)) {
        const uint64_t Offset =
            Shape.Entries == JumpTableShape::Entry::SignedOffset
                ? static_cast<uint64_t>(
                      llvm::SignExtend64(*Entry, Shape.EntryBytes * 8))
                : *Entry;
        Target = (Shape.Base + (Offset << Shape.Shift)) &
                 llvm::maskTrailingOnes<uint64_t>(Registers.AddressBytes * 8);
      }
      if (!Target) {
        Jump.Targets.clear();
        Jump.Why = "an entry of its jump table at 0x" + llvm::utohexstr(At) +
                   " is not in memory that is read-only once loaded";
        return;
      }

      Jump.Targets.push_back(*Target);
    }
    Jump.Kind = JumpKind::Table;
    Jump.Index = Indices.Index != NoValue ? Indices.Index : Shape.Index;
    return;
  }

  if (!FrameGivenBack) {
    Jump.Why = "it is not a jump table this route reads and its frame is "
               "still in place";
    Jump.Unmatched = true;
    return;
  }
  if (!isCalleePointer(Destination, S.Block, 0)) {
    Jump.Why = "its destination is not known to be another function";
    return;
  }
  Jump.Kind = JumpKind::Tail;
}

} // namespace

namespace {

/// \p Address as Table + Index * Scale with a constant table.
bool matchScaledIndex(const ValueGraph &Values, Value Address,
                      unsigned AddressBytes, unsigned Scale, Value &Index,
                      uint64_t &Table) {
  const ValueNode &N = Values.node(Address);
  if (N.Kind != ValueKind::Operation || N.Opcode != NdOp::INT_ADD ||
      N.Size != AddressBytes || !Values.isConstant(N.B))
    return false;
  Table = Values.constantBits(N.B);
  if (Scale == 1) {
    Index = N.A;
    return true;
  }
  const ValueNode &Scaled = Values.node(N.A);
  if (Scaled.Kind != ValueKind::Operation || Scaled.Size != AddressBytes)
    return false;
  const std::optional<uint64_t> Factor = Values.asConstant(Scaled.B);
  if (!Factor)
    return false;
  if ((Scaled.Opcode == NdOp::INT_MULT && *Factor == Scale) ||
      (Scaled.Opcode == NdOp::INT_LEFT && *Factor < 8 &&
       (uint64_t(1) << *Factor) == Scale)) {
    Index = Scaled.A;
    return true;
  }
  return false;
}

} // namespace

bool neverd::fast::matchGeneralJumpTable(const ValueGraph &Values,
                                         unsigned AddressBytes,
                                         Value Destination,
                                         JumpTableShape &Shape) {
  const ValueNode &N = Values.node(Destination);
  if (N.Size != AddressBytes)
    return false;
  Shape.Shift = 0;
  if (N.Kind == ValueKind::Load && N.Aux == 0) {
    if (!matchScaledIndex(Values, N.A, AddressBytes, AddressBytes, Shape.Index,
                          Shape.Table))
      return false;
    Shape.EntryBytes = AddressBytes;
    Shape.Entries = JumpTableShape::Entry::Address;
    Shape.Base = 0;
    return true;
  }
  if (N.Kind != ValueKind::Operation || N.Opcode != NdOp::INT_ADD ||
      !Values.isConstant(N.B))
    return false;
  Shape.Base = Values.constantBits(N.B);
  Value Offset = N.A;
  if (Values.isOperation(Offset, NdOp::INT_LEFT)) {
    const ValueNode &Shifted = Values.node(Offset);
    const std::optional<uint64_t> Count = Values.asConstant(Shifted.B);
    if (!Count || *Count >= 8)
      return false;
    Shape.Shift = static_cast<unsigned>(*Count);
    Offset = Shifted.A;
  }
  // An entry as wide as an address is not widened at all: the sum wraps
  // at that width, so its sign makes no difference.
  if (const ValueNode &Whole = Values.node(Offset);
      Whole.Kind == ValueKind::Load && Whole.Aux == 0 &&
      Whole.Size == AddressBytes) {
    if (!matchScaledIndex(Values, Whole.A, AddressBytes, AddressBytes,
                          Shape.Index, Shape.Table))
      return false;
    Shape.EntryBytes = AddressBytes;
    Shape.Entries = JumpTableShape::Entry::SignedOffset;
    return true;
  }
  // Widened once with its sign, or with zeros any number of times: a
  // value widened with zeros and then with its sign is still unsigned.
  const ValueNode *Extended = &Values.node(Offset);
  if (Extended->Kind != ValueKind::Operation ||
      (Extended->Opcode != NdOp::INT_SEXT &&
       Extended->Opcode != NdOp::INT_ZEXT))
    return false;
  bool Signed = Extended->Opcode == NdOp::INT_SEXT;
  while (Values.isOperation(Extended->A, NdOp::INT_ZEXT)) {
    Extended = &Values.node(Extended->A);
    Signed = false;
  }
  const ValueNode &Entry = Values.node(Extended->A);
  if (Entry.Kind != ValueKind::Load || Entry.Aux != 0 ||
      (Entry.Size != 1 && Entry.Size != 2 && Entry.Size != 4) ||
      !matchScaledIndex(Values, Entry.A, AddressBytes, Entry.Size, Shape.Index,
                        Shape.Table))
    return false;
  Shape.EntryBytes = Entry.Size;
  Shape.Entries = Signed ? JumpTableShape::Entry::SignedOffset
                         : JumpTableShape::Entry::UnsignedOffset;
  return true;
}

void neverd::fast::resolveComputedJumps(
    const BinaryImage &Image, const RegisterModel &Registers,
    const ImageNames &Names, const FunctionGraph &Graph,
    const FunctionBody &Body, ValueGraph &Values, va_t FunctionEntry,
    std::vector<ResolvedJump> &Jumps, const CallFacts *Facts) {
  Jumps.clear();
  Resolver R(Image, Registers, Names, Graph, Body, Values, FunctionEntry,
             Facts);
  for (uint32_t I = 0; I < Body.Statements.size(); ++I)
    if (Body.Statements[I].Kind == StatementKind::ComputedJump) {
      Jumps.emplace_back();
      R.resolve(I, Jumps.back());
    }
}

bool neverd::fast::sourcesOf(const RegisterModel &Registers,
                             const FunctionGraph &Graph,
                             const FunctionBody &Body, ValueGraph &Values,
                             Value V,
                             llvm::SmallVectorImpl<uint64_t> &Constants,
                             llvm::SmallVectorImpl<uint32_t> &Calls,
                             unsigned &Narrowest, unsigned &NarrowestSigned) {
  llvm::SmallVector<Value, 16> Work{V};
  llvm::SmallVector<Value, 16> Seen;
  unsigned Budget = fast::limits::kMaxSourceValues;
  while (!Work.empty()) {
    const Value Next = Work.pop_back_val();
    if (llvm::is_contained(Seen, Next))
      continue;
    if (Next == NoValue || Budget-- == 0)
      return false;
    Seen.push_back(Next);
    const ValueNode &N = Values.node(Next);
    switch (N.Kind) {
    case ValueKind::Constant:
      Constants.push_back(Values.constantBits(Next));
      break;
    case ValueKind::Result: {
      // The integer result of a call to a known destination.
      const Statement &S = Body.Statements[N.A];
      if (N.B != 0 || S.Kind != StatementKind::Call || S.ThroughSlot ||
          S.A != NoValue)
        return false;
      Calls.push_back(N.A);
      break;
    }
    case ValueKind::Entry: {
      // What the blocks before leave in the register; where paths start,
      // what the function was entered with, which may be anything.
      const Block &B = Graph.Blocks[N.B];
      if (B.Dominator == NoBlock)
        return false;
      for (uint32_t Pred : Graph.preds(B))
        Work.push_back(cellAtEnd(Registers, Body, Values, Pred, N.A));
      break;
    }
    case ValueKind::Operation:
      // Widening with zeros changes no value; widening with the sign
      // changes one with the sign set; keeping the low bytes changes one
      // they do not hold.
      if (N.Opcode == NdOp::INT_ZEXT) {
        Work.push_back(N.A);
        break;
      }
      if (N.Opcode == NdOp::INT_SEXT) {
        NarrowestSigned =
            std::min<unsigned>(NarrowestSigned, Values.node(N.A).Size);
        Work.push_back(N.A);
        break;
      }
      if (N.Opcode == NdOp::SUBBYTES &&
          Values.asConstant(N.B) == std::optional<uint64_t>(0)) {
        Narrowest = std::min<unsigned>(Narrowest, N.Size);
        Work.push_back(N.A);
        break;
      }
      return false;
    default:
      return false;
    }
  }
  return true;
}

bool neverd::fast::sourcesFit(uint64_t Largest, unsigned Narrowest,
                              unsigned NarrowestSigned) {
  return (Narrowest >= 8 || Largest < uint64_t(1) << (8 * Narrowest)) &&
         (NarrowestSigned >= 8 || Largest < uint64_t(1)
                                                << (8 * NarrowestSigned - 1));
}
