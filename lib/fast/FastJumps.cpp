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
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <optional>

using namespace neverd;
using namespace neverd::fast;

namespace {

class Resolver {
public:
  Resolver(const BinaryImage &Image, const RegisterModel &Registers,
           const ImageNames &Names, const FunctionGraph &Graph,
           const FunctionBody &Body, ValueGraph &Values, va_t FunctionEntry)
      : Image(Image), Registers(Registers), Names(Names), Graph(Graph),
        Body(Body), Values(Values), FunctionEntry(FunctionEntry) {}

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
  /// The bound on \p Index that \p Condition holding, or failing, gives.
  std::optional<uint64_t> boundFrom(Value Condition, bool Holds, Value Index);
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
  llvm::DenseMap<Value, Value> Memo;
};

Value Resolver::atEnd(uint32_t Block, uint32_t Cell) {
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
  enum { Other, Same, Signed, Wider };
  // The low bytes of an index its form bounds below their weight, widened
  // either way, are the index: a test of the low word of a register whose
  // byte a mask keeps tests that byte.
  const std::optional<uint64_t> Fits = boundByForm(Narrow, 0);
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
  if (Bound && Tested == Wider && WholeFits < 64 &&
      *Bound >= uint64_t(1) << WholeFits)
    return std::nullopt;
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
  // A mask too wide to bound a table, as one that keeps a register's low
  // word, leaves a guard to.
  const std::optional<uint64_t> ByForm = boundByForm(Index, 0);
  if (ByForm && *ByForm < fast::limits::kMaxJumpTableEntries)
    return ByForm;
  // Guards on the only way into the block. Each branch passed on the way
  // back either bounds the index, or tests something the index does not
  // come from, or is carried further back until the block before shows
  // which: a test of the index that is not understood might be the tighter
  // one, and a table read past its end names code that is not its cases.
  struct Guard {
    Value Condition;
    bool Holds;
  };
  llvm::SmallVector<Guard, 4> Pending, Still;
  llvm::SmallVector<Value, 8> Leaves, Tested;
  std::optional<uint64_t> Best = ByForm;
  for (unsigned Step = 0; Step < fast::limits::kMaxGuardChain; ++Step) {
    const fast::Block &G = Graph.Blocks[Block];
    if (G.PredCount != 1)
      return std::nullopt;
    const uint32_t Pred = Graph.Preds[G.FirstPred];
    const BlockBody &P = Body.Blocks[Pred];
    if (!P.Evaluated || Pred == Block)
      return std::nullopt;
    Memo.clear();
    Index = pullBack(Index, Block, Pred, 0);
    if (Index == NoValue)
      return std::nullopt;
    for (Guard &Carried : Pending)
      if ((Carried.Condition = pullBack(Carried.Condition, Block, Pred, 0)) ==
          NoValue)
        return std::nullopt;
    const llvm::ArrayRef<Statement> Statements = Body.statements(P);
    if (!Statements.empty() && Statements.back().Kind == StatementKind::Branch)
      Pending.push_back(
          {Statements.back().A, Graph.Blocks[Pred].Taken == Block});
    if (const std::optional<uint64_t> Bound = boundByForm(Index, 0))
      Best = Best ? std::min(*Best, *Bound) : *Bound;
    Leaves.clear();
    leavesOf(Index, Leaves, 0);
    Still.clear();
    for (const Guard &Test : Pending) {
      if (const std::optional<uint64_t> Bound =
              boundFrom(Test.Condition, Test.Holds, Index)) {
        Best = Best ? std::min(*Best, *Bound) : *Bound;
        continue;
      }
      Tested.clear();
      leavesOf(Test.Condition, Tested, 0);
      if (llvm::any_of(Tested, [&](Value Leaf) {
            return llvm::is_contained(Leaves, Leaf);
          }))
        Still.push_back(Test);
    }
    if (Best && Still.empty())
      return Best;
    Pending.assign(Still.begin(), Still.end());
    Block = Pred;
  }
  return std::nullopt;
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
  if (Depth > fast::limits::kMaxGuardChain)
    return false;
  const ValueNode N = Values.node(V);
  switch (N.Kind) {
  case ValueKind::Result:
    return true;
  case ValueKind::Constant:
    // The address of another function.
    return Values.constantBits(V) != FunctionEntry &&
           Names.Functions.count(Values.constantBits(V)) != 0;
  case ValueKind::Load: {
    if (N.Aux != 0 || scalesIndex(N.A, 0))
      return false;
    const std::optional<uint64_t> Slot = Values.asConstant(N.A);
    if (!Slot)
      return true;
    // A fixed slot: an import's, one the program can change, or one that
    // holds another function's address for good.
    if (Names.Imports.count(*Slot) ||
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
    for (uint32_t Pred : Graph.preds(G)) {
      if (!Body.Blocks[Pred].Evaluated)
        return false;
      if (!isCalleePointer(atEnd(Pred, N.A), Pred, Depth + 1))
        return false;
    }
    return true;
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
  // caller's call left it: the return address on top.
  const Value StackPointer = Operands.empty() ? NoValue : Operands.back();
  const bool FrameGivenBack = StackPointer != NoValue &&
                              Values.isStack(StackPointer) &&
                              Values.stackOffset(StackPointer) == 0;

  if (S.A == NoValue) {
    // Through a slot at a constant address.
    if (!FrameGivenBack) {
      Jump.Why = "it jumps through a slot with its frame still in place";
      return;
    }
    if (!Names.Imports.count(S.Target) &&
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

    const std::optional<uint64_t> Bound = boundOf(Shape.Index, S.Block);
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
      const va_t At = Shape.Table + I * Shape.EntryBytes;
      std::optional<uint64_t> Target;
      if (Shape.Entries == JumpTableShape::Entry::Address) {
        // The loader's readers: of an address of a function, and of a case
        // within one, which only 32-bit PE images give a reader of their
        // own for.
        size_t Work = 0;
        if (const std::optional<va_t> Pointer =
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
    Jump.Index = Shape.Index;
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

void neverd::fast::resolveComputedJumps(const BinaryImage &Image,
                                        const RegisterModel &Registers,
                                        const ImageNames &Names,
                                        const FunctionGraph &Graph,
                                        const FunctionBody &Body,
                                        ValueGraph &Values, va_t FunctionEntry,
                                        std::vector<ResolvedJump> &Jumps) {
  Jumps.clear();
  Resolver R(Image, Registers, Names, Graph, Body, Values, FunctionEntry);
  for (uint32_t I = 0; I < Body.Statements.size(); ++I)
    if (Body.Statements[I].Kind == StatementKind::ComputedJump) {
      Jumps.emplace_back();
      R.resolve(I, Jumps.back());
    }
}
