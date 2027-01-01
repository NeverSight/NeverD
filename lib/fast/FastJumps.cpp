//===- FastJumps.cpp - Computed jumps of the fast route -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Classification of computed jumps and the evidence for their successors.
///
//===----------------------------------------------------------------------===//

#include "FastJumps.h"

#include "FastCodeLabels.h"
#include "FastImageBytes.h"
#include "FastOpenTables.h"

#include "neverd/fast/Limits.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/libc/LibCNoWrite.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/ARM/IndexedDispatch.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/SPUCode.h"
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
#include <utility>
#include <vector>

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
           const FunctionBody &Body, ValueGraph &Values,
           const ExploredFunction &Function, const CallFacts *Facts,
           bool ReadsOpenTables)
      : Image(Image), Registers(Registers), Names(Names), Graph(Graph),
        Body(Body), Values(Values), FunctionEntry(Function.Entry),
        Function(Function), Facts(Facts), ReadsOpenTables(ReadsOpenTables) {}

  void resolve(uint32_t Index, ResolvedJump &Jump);
  /// Whether a jump resolved so far asked for the bound of what a function
  /// returns, and to forget it.
  bool takeAskedResults() { return std::exchange(AskedResults, false); }

private:
  /// What register cell \p Cell holds where \p Block ends, in the values of
  /// that block.
  Value atEnd(uint32_t Block, uint32_t Cell);
  /// An entry cell's one reaching definition, or the cell itself if
  /// there are several or not all predecessors can be read.
  Value definition(Value V);
  llvm::DenseMap<Value, Value> Definitions;
  unsigned ProofSteps = 0;
  /// The low Bytes of the value equal Root + Offset modulo their width.
  struct LowPart {
    Value Root;
    unsigned Bytes;
    uint64_t Offset;
  };
  LowPart lowPart(Value V, bool AcrossBlocks = true);
  /// A guard testing an unsigned difference can bound the unadjusted
  /// index, including when the index was widened before the guard.
  std::optional<uint64_t> guardedRange(Value Index, uint32_t Block,
                                       uint64_t &First,
                                       uint32_t Incoming = NoBlock);
  /// Does every path into the jump rule out this case?
  bool excluded(Value Index, uint64_t Case, uint32_t Block);
  llvm::SmallVector<std::pair<uint32_t, Value>, 4> Selectors;
  /// The cases of the table read last, where they say nothing of the jump
  /// they were read for. An interpreter ends each operation with a copy of
  /// its dispatch, and all of them go by one table.
  struct {
    JumpTableShape Shape;
    uint64_t First = 0;
    uint64_t Count = 0;
    bool MayEnd = false;
    ResolvedJump Cases;
    bool readBy(const JumpTableShape &By, uint64_t From, uint64_t Entries,
                bool Open) const {
      return !Cases.Targets.empty() && Shape.Table == By.Table &&
             Shape.EntryBytes == By.EntryBytes && Shape.Entries == By.Entries &&
             Shape.Base == By.Base && Shape.Shift == By.Shift &&
             First == From && Count == Entries && MayEnd == Open;
    }
  } LastTable;
  /// Classifies \p S, which goes to \p Destination, a value where \p Block
  /// ends, where that is read from a jump table: false where it is not.
  bool throughTable(const Statement &S, Value Destination, uint32_t Block,
                    bool FrameGivenBack, ResolvedJump &Jump);
  /// \p S goes to what every way into its block reads from a jump table, as
  /// where a compiler that saves space lets all operations of an interpreter
  /// end in one jump: to a case of one of those tables, which the address
  /// itself tells. False where some way brings anything else.
  bool throughTablesBefore(const Statement &S, Value Destination,
                           ResolvedJump &Jump);
  /// Enumerate the values of a masked offset, carrying each through the
  /// arithmetic that turns it into a byte offset into a run of code.
  bool offsets(Value V, llvm::SmallVectorImpl<uint64_t> &Out, unsigned Depth);
  bool codeOffsets(Value Destination, ResolvedJump &Jump);
  /// \p V, a value of block \p Of, in the values of its one predecessor
  /// \p Pred; NoValue when it has no such form.
  Value pullBack(Value V, uint32_t Of, uint32_t Pred, unsigned Depth);
  /// \p Destination with the offset into its table written as the index it
  /// scales, where every way into \p Block scaled the index already, as a
  /// delay slot of the guard's branch does; NoValue where none did.
  Value rescaledTable(Value Destination, uint32_t Block);
  Value indexFromOffset(Value Offset, uint32_t Block, unsigned Shift);
  bool signedPointerTable(Value V, uint32_t Block, JumpTableShape &Shape,
                          int64_t &SlotBase);
  /// What \p Block stored whole in the frame slot of \p Size bytes at
  /// \p Offset before memory stood as it does under \p Order, with no
  /// statement after that store that the route takes to change the frame:
  /// the rule by which a block reads back its own slots. NoValue when it
  /// stored nothing there so.
  Value storedBy(uint32_t Block, int64_t Offset, unsigned Size,
                 uint32_t Order) const;
  /// The largest value \p Index, a value of \p Block, can have where the
  /// block's end is reached. \p Unchecked is set where no guard lets through
  /// less than the index's form does, or the values it is given.
  std::optional<uint64_t> boundOf(Value Index, uint32_t Block, bool &Unchecked);
  std::optional<uint64_t> selectorBound(Value Index);
  std::optional<uint64_t> boundByForm(Value V, unsigned Depth);
  /// The largest value \p Index can be where every value it is carried
  /// from is a constant or what a function returns that only returns
  /// constants, as a compiler that knows a callee's results leaves a table
  /// of them unguarded.
  std::optional<uint64_t> boundBySources(Value Index);
  bool FromCallClobber = false;
  bool AskedResults = false;
  /// Whether the last search for guards ended at a block paths the graph
  /// leaves out lead to, with an index they bring there: one of them may hold
  /// a tighter guard (Block::Joined).
  bool LeftOut = false;
  /// Whether \p V, a value of a block, is made from what a register or a slot
  /// of the frame held where the block starts.
  bool broughtIn(Value V, unsigned Depth) const;
  /// The bound on \p Index that \p Condition holding, or failing, gives.
  std::optional<uint64_t> boundFrom(Value Condition, bool Holds, Value Index,
                                    unsigned Depth = 0);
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
  /// The largest value of an index, and whether a guard says so or only what
  /// the index is.
  struct IndexBound {
    uint64_t Most;
    bool Checked;
  };
  /// Whether \p Test is understood as a guard of \p Index: it bounds it,
  /// tightening \p Best, rules out one value, adding it to \p Excluded, or
  /// bounds nothing, as a test of equality or one of order between two
  /// values neither of which is a number. A test of order against a number
  /// not read is not: it might be the tighter bound.
  bool readGuard(const Guard &Test, Value Index,
                 std::optional<IndexBound> &Best,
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
  std::optional<IndexBound> guardsBack(Value Index, uint32_t Block,
                                       llvm::SmallVector<Guard, 4> Pending,
                                       std::optional<IndexBound> Best,
                                       llvm::SmallVector<uint64_t, 4> Excluded,
                                       llvm::SmallVectorImpl<Passed> &Path,
                                       unsigned &Budget);
  /// The registers, reads and results \p V is computed from.
  void leavesOf(Value V, llvm::SmallVectorImpl<Value> &Leaves, unsigned Depth);
  /// The \p Bytes of a table's entry at \p At that is an offset, read from
  /// memory that is read-only once the image is loaded and that the loader
  /// relocates nothing in.
  std::optional<uint64_t> offsetEntry(va_t At, unsigned Bytes) const;

  /// The case \p Index of a jump that goes to \p Address. The machine clears
  /// the low bits it keeps for itself in an address of code, as ARM's mark of
  /// Thumb code.
  JumpCase caseAt(va_t Address, uint32_t Index) const {
    return {Address & ~va_t(Registers.JumpClears), Index,
            Registers.ModeByAddress && (Address & 1)};
  }
  /// What the entry of \p Shape's table at \p At names, or nothing where the
  /// image does not keep that for good. \p Settled is set where it is the
  /// address the loader leaves there, which may be one of anything.
  std::optional<uint64_t> destinationOf(const JumpTableShape &Shape, va_t At,
                                        bool &Settled) const;
  /// \p Shape's table read to its end, where no code checks its index and
  /// \p Mask is all that the index's form says of its largest value;
  /// nothing where the image does not show the end.
  std::optional<OpenTable> readOpenTable(const JumpTableShape &Shape,
                                         std::optional<uint64_t> Mask);
  /// Whether the table \p Shape reads holds the entries of functions and
  /// no address inside this one, so that a jump through it leaves for one of
  /// them. \p First to \p Last are the entries a check lets through; where
  /// \p Checked is false, the index may have other values too, and the
  /// entries that say so are those from the first one on.
  bool holdsFunctions(const JumpTableShape &Shape, uint64_t First,
                      std::optional<uint64_t> Last, bool Checked);
  /// The listed function whose address the slot at \p Slot holds for good.
  std::optional<va_t> functionHeldAt(va_t Slot) const;
  /// Whether a pointer this function loads may name a place in it other than
  /// its entry.
  bool mayLeadBack();
  std::optional<bool> LeadsBack;
  OpenTableReader &openTables() {
    if (!OpenTables)
      OpenTables.emplace(Image, Registers, FunctionEntry);
    return *OpenTables;
  }
  std::optional<OpenTableReader> OpenTables;
  /// Whether \p V, a value of \p Block, can only be the address of code
  /// outside the function: something a call returned, a pointer read from
  /// memory at an address no index scales, a register as the function
  /// received it, one the program keeps encoded, or one of these carried
  /// here from every predecessor. Arithmetic that makes an address is what
  /// a jump table does.
  bool isCalleePointer(Value V, uint32_t Block);
  bool scansRecords(Value Index, uint32_t Block, va_t Table);
  std::optional<uint64_t> sortedRecordCount(const Statement &Jump, va_t Table);
  bool sortedCallbacks(const Statement &Jump, Value Destination);
  /// Whether \p V decodes a pointer a program keeps in memory it writes
  /// under a key from there, as C runtimes keep the functions they call
  /// back: nothing else is computed so.
  bool encodedPointer(Value V) const;
  bool returnRelative(Value Destination, Value StackPointer) const;
  bool packedPointer(Value V);
  bool zeroUpper(Value V, unsigned Bytes);
  bool sameLowWordField(Value Word, Value Wide);
  bool mutableRecord(Value Index, uint32_t Block, uint64_t Table);
  /// Return true for a fully modeled signed byte. An empty set means the
  /// guards are contradictory or may allow a negative slot.
  bool signedByteCases(Value Index, uint32_t Block,
                       llvm::SmallVectorImpl<uint32_t> &Cases);
  bool earlierCases(Value Index, uint32_t Block,
                    llvm::SmallVectorImpl<uint32_t> &Cases);
  bool scalesIndex(Value V, unsigned Depth);

  const BinaryImage &Image;
  const RegisterModel &Registers;
  const ImageNames &Names;
  const FunctionGraph &Graph;
  const FunctionBody &Body;
  ValueGraph &Values;
  va_t FunctionEntry;
  const ExploredFunction &Function;
  const CallFacts *Facts;
  const bool ReadsOpenTables;
  llvm::DenseMap<Value, Value> Memo;
};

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
    if (Of == NoBlock) {
      // Substitute only constants. An index printed at the jump must
      // still refer to values available in that block.
      const Value Source = definition(V);
      Result = Values.isConstant(Source) ? Source : V;
    } else if (N.B == Of)
      Result = atEnd(Pred, N.A);
    break;
  case ValueKind::Load:
    if (const Value Address = pullBack(N.A, Of, Pred, Depth + 1)) {
      // A frame slot the predecessor stored to holds what it stored there.
      if (Pred != NoBlock && N.Aux == 0 && Values.isStack(Address))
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
    bool Ok = !Values.isNamedOperation(V);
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

Value Resolver::indexFromOffset(Value Offset, uint32_t Block, unsigned Shift) {
  const unsigned Bytes = Values.node(Offset).Size;
  // Every way in has to give the offset as a value scaled by the entry's
  // size: its low bits are then clear, and the offset over that size is the
  // index.
  const fast::Block &G = Graph.Blocks[Block];
  if (Block == Graph.Entry || G.ExceptionEntry || !G.PredCount || Bytes > 8)
    return NoValue;
  for (uint32_t K = 0; K < G.PredCount; ++K) {
    const uint32_t Pred = Graph.Preds[G.FirstPred + K];
    if (!Body.Blocks[Pred].Evaluated || Pred == Block)
      return NoValue;
    Memo.clear();
    const Value Before = pullBack(Offset, Block, Pred, 0);
    if (Before == NoValue || !Values.isOperation(Before, NdOp::INT_LEFT) ||
        Values.node(Before).Size != Bytes ||
        Values.asConstant(Values.node(Before).B) !=
            std::optional<uint64_t>(Shift))
      return NoValue;
  }
  const Value Count = Values.constant(Shift, Bytes);
  return Values.operation(NdOp::INT_RIGHT, Bytes, Offset, Count);
}

// An ABI such as MIPS n32 carries both slot addresses and code pointers
// in wider registers. A relative jump uses sext32(gp + load32(slot)) with
// slot = sext32(base + index * 4) + displacement. The additions on opposite
// sides of each extension must remain in their original widths.
bool Resolver::signedPointerTable(Value V, uint32_t Block,
                                  JumpTableShape &Shape, int64_t &SlotBase) {
  const unsigned Bytes = Registers.SignedPointerBytes;
  const auto Widens = [&](Value X) {
    return Values.isOperation(X, NdOp::INT_SEXT) &&
           Values.node(X).Size == Registers.AddressBytes &&
           Values.node(Values.node(X).A).Size == Bytes;
  };
  if (Bytes != sizeof(uint32_t) || !Widens(V))
    return false;

  const Value Target = Values.node(V).A;
  const bool Relative = Values.isOperation(Target, NdOp::INT_ADD);
  const Value Base = Relative ? Values.node(Target).B : NoValue;
  if (Relative &&
      (!Values.isConstant(Base) || Values.node(Base).Size != Bytes ||
       Values.node(Base).Aux != ValueGraph::IsAddress))
    return false;
  const auto Read = Values.node(Relative ? Values.node(Target).A : Target);
  if (Read.Kind != ValueKind::Load || Read.Aux || Read.Size != Bytes)
    return false;
  Value Address = Read.A;
  int64_t Displacement = 0;
  if (Values.isOperation(Address, NdOp::INT_ADD)) {
    const auto &Add = Values.node(Address);
    if (Add.Size != Registers.AddressBytes || !Values.isConstant(Add.B) ||
        Values.node(Add.B).Aux)
      return false;
    Displacement = static_cast<int64_t>(Values.constantBits(Add.B));
    if (!llvm::isInt<16>(Displacement))
      return false;
    Address = Add.A;
  }
  if (!Widens(Address))
    return false;
  const Value Inner = Values.node(Address).A;
  const auto Sum = Values.node(Inner);
  if (!Values.isOperation(Inner, NdOp::INT_ADD) || !Values.isConstant(Sum.B) ||
      Values.node(Sum.B).Size != Bytes)
    return false;
  Value Index = NoValue;
  uint64_t Table = 0;
  if (!matchScaledIndex(Values, Inner, Bytes, Bytes, Index, Table)) {
    if (!Values.isOperation(Sum.A, NdOp::SUBBYTES) ||
        Values.node(Sum.A).Size != Bytes ||
        Values.asConstant(Values.node(Sum.A).B) != 0 ||
        Values.node(Values.node(Sum.A).A).Kind != ValueKind::Entry)
      return false;
    // The guard's delay slot may have scaled the index on the way here.
    Index = indexFromOffset(Sum.A, Block, llvm::countr_zero(Bytes));
    if (!Index)
      return false;
    Table = Values.constantBits(Sum.B);
  }

  SlotBase = llvm::SignExtend64<32>(Table);
  const int64_t Start = SlotBase + Displacement;
  if (!llvm::isInt<32>(Start) || Start % int64_t(Bytes))
    return false;
  Shape.Index = Index;
  Shape.Table = uint32_t(Start);
  Shape.EntryBytes = Bytes;
  Shape.Entries = Relative ? JumpTableShape::Entry::SignedWordOffset
                           : JumpTableShape::Entry::Address;
  Shape.Base = Relative ? Values.constantBits(Base) : 0;
  Shape.Shift = 0;
  return true;
}

Value Resolver::rescaledTable(Value Destination, uint32_t Block) {
  // The table's entry, as the general forms read it: the destination, or
  // what it adds to a base, widened or not.
  const auto EntryOf = [&](Value V) -> Value {
    if (Values.isOperation(V, NdOp::INT_ADD))
      V = Values.node(V).A;
    while (Values.isOperation(V, NdOp::INT_SEXT) ||
           Values.isOperation(V, NdOp::INT_ZEXT))
      V = Values.node(V).A;
    return Values.node(V).Kind == ValueKind::Load ? V : NoValue;
  };
  const Value Entry = EntryOf(Destination);
  if (Entry == NoValue)
    return NoValue;
  const ValueNode Read = Values.node(Entry);
  const ValueNode Address = Values.node(Read.A);
  if (Read.Aux != 0 || !llvm::has_single_bit(unsigned(Read.Size)) ||
      Address.Kind != ValueKind::Operation || Address.Opcode != NdOp::INT_ADD ||
      !Values.isConstant(Address.B) ||
      Values.node(Address.A).Kind != ValueKind::Entry)
    return NoValue;
  const Value Offset = Address.A;
  const unsigned Bytes = Values.node(Offset).Size;
  const uint64_t Shift = llvm::countr_zero(unsigned(Read.Size));
  const Value Index = indexFromOffset(Offset, Block, Shift);
  if (!Index)
    return NoValue;
  const Value Count = Values.constant(Shift, Bytes);
  const Value Scaled = Values.operation(NdOp::INT_LEFT, Bytes, Index, Count);
  if (!Values.isOperation(Scaled, NdOp::INT_LEFT))
    return NoValue;
  const Value Moved = Values.load(
      Values.operation(NdOp::INT_ADD, Address.Size, Scaled, Address.B), Read.B,
      Read.Size, Read.Aux);
  // The same widening and base around the entry.
  llvm::SmallVector<ValueNode, 4> Around;
  for (Value V = Destination; V != Entry;) {
    const ValueNode &N = Values.node(V);
    Around.push_back(N);
    V = N.A;
  }
  Value Rebuilt = Moved;
  for (auto It = Around.rbegin(); It != Around.rend(); ++It)
    Rebuilt = Values.operation(It->Opcode, It->Size, Rebuilt, It->B);
  return Rebuilt;
}

Value Resolver::definition(Value V) {
  if (Values.node(V).Kind != ValueKind::Entry)
    return V;
  if (const auto It = Definitions.find(V); It != Definitions.end())
    return It->second;
  llvm::SmallVector<Value, 16> Work{V};
  Value Found = NoValue;
  for (size_t I = 0; I < Work.size(); ++I) {
    const ValueNode Cell = Values.node(Work[I]);
    const Block &G = Graph.Blocks[Cell.B];
    if (Cell.B == Graph.Entry || G.ExceptionEntry || !G.PredCount) {
      if (Found && Found != Work[I])
        return V;
      Found = Work[I];
      continue;
    }
    for (uint32_t Pred : Graph.preds(G)) {
      if (++ProofSteps > fast::limits::kMaxCaseProofSteps ||
          !Body.Blocks[Pred].Evaluated)
        return V;
      const Value Before = atEnd(Pred, Cell.A);
      const ValueNode &N = Values.node(Before);
      if (N.Kind == ValueKind::Entry && N.A == Cell.A) {
        if (!llvm::is_contained(Work, Before))
          Work.push_back(Before);
        continue;
      }
      if (Found && Found != Before)
        return V;
      Found = Before;
    }
  }
  if (!Found)
    return V;
  Definitions[V] = Found;
  return Found;
}

Resolver::LowPart Resolver::lowPart(Value V, bool AcrossBlocks) {
  unsigned Bytes = Values.node(V).Size;
  uint64_t Offset = 0;
  for (unsigned Depth = 0; Depth < fast::limits::kMaxGuardExpressionDepth;
       ++Depth) {
    if (AcrossBlocks)
      V = definition(V);
    const ValueNode N = Values.node(V);
    Bytes = std::min<unsigned>(Bytes, N.Size);
    if (N.Kind != ValueKind::Operation)
      break;
    if (N.Opcode == NdOp::INT_SEXT || N.Opcode == NdOp::INT_ZEXT ||
        (N.Opcode == NdOp::SUBBYTES && Values.asConstant(N.B) == 0)) {
      V = N.A;
      continue;
    }
    if ((N.Opcode != NdOp::INT_ADD && N.Opcode != NdOp::INT_SUB) ||
        !Values.isConstant(N.B) || Values.node(N.B).Aux)
      break;
    const uint64_t By = Values.constantBits(N.B);
    Offset += N.Opcode == NdOp::INT_ADD ? By : -By;
    V = N.A;
  }
  return {V, Bytes, Offset};
}

// A narrow comparison can also bound a full register after a join if
// every incoming definition clears the untested high bytes. Follow
// unchanged cells only. An incoming register is not such a definition.
bool Resolver::zeroUpper(Value V, unsigned Bytes) {
  llvm::SmallVector<Value, 8> Work{V};
  bool Defined = false;
  for (size_t I = 0; I < Work.size(); ++I) {
    const ValueNode N = Values.node(Work[I]);
    if ((N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT &&
         Values.node(N.A).Size <= Bytes) ||
        (N.Kind == ValueKind::Constant && !N.Aux &&
         Values.constantBits(Work[I]) <=
             llvm::maskTrailingOnes<uint64_t>(8 * Bytes))) {
      Defined = true;
      continue;
    }
    if (N.Kind != ValueKind::Entry || N.B == Graph.Entry)
      return false;
    const Block &G = Graph.Blocks[N.B];
    if (G.ExceptionEntry || !G.PredCount)
      return false;
    for (uint32_t Pred : Graph.preds(G)) {
      if (++ProofSteps > fast::limits::kMaxCaseProofSteps ||
          !Body.Blocks[Pred].Evaluated)
        return false;
      const Value Before = atEnd(Pred, N.A);
      if (!llvm::is_contained(Work, Before))
        Work.push_back(Before);
    }
  }
  return Defined;
}

std::optional<uint64_t> Resolver::guardedRange(Value Index, uint32_t Block,
                                               uint64_t &First,
                                               uint32_t Incoming) {
  bool ClosedLoop = false;
  for (unsigned Depth = 0; Depth < fast::limits::kMaxGuardChain; ++Depth) {
    const auto &G = Graph.Blocks[Block];
    if (ClosedLoop || Block == Graph.Entry || G.ExceptionEntry ||
        (G.PredCount != 1 && Incoming == NoBlock))
      break;
    const uint32_t Pred =
        Incoming != NoBlock ? Incoming : Graph.Preds[G.FirstPred];
    // The branch that ends a given incoming block decides that one edge,
    // so it bounds the index there even where the edge closes a loop. No
    // block before it is read: the walk would go around the loop.
    const bool OwnEdge = Incoming != NoBlock;
    Incoming = NoBlock;
    const auto &P = Graph.Blocks[Pred];
    ClosedLoop = P.OrderIndex >= G.OrderIndex;
    if (!Body.Blocks[Pred].Evaluated || (ClosedLoop && !OwnEdge))
      break;
    const bool Holds = P.Taken == Block;
    Memo.clear();
    Index = pullBack(Index, Block, Pred, 0);
    if (!Index)
      break;
    Block = Pred;
    const auto Statements = Body.statements(Body.Blocks[Pred]);
    if (P.Next == P.Taken || Statements.empty() ||
        Statements.back().Kind != StatementKind::Branch)
      continue;
    const ValueNode C = Values.node(Statements.back().A);
    if (C.Kind != ValueKind::Operation ||
        (C.Opcode != NdOp::INT_LESS && C.Opcode != NdOp::INT_LESSEQUAL))
      continue;
    Value Narrow = definition(Index);
    const bool Across = Index != Narrow;
    const bool Signed = Values.isOperation(Narrow, NdOp::INT_SEXT);
    if (Signed || Values.isOperation(Narrow, NdOp::INT_ZEXT))
      Narrow = Values.node(Narrow).A;
    const unsigned Bytes = Values.node(Narrow).Size;
    if (!Bytes || Bytes > sizeof(uint64_t))
      continue;
    const uint64_t Mask = llvm::maskTrailingOnes<uint64_t>(8 * Bytes);
    const LowPart Wanted = lowPart(Narrow, Across);
    if (Wanted.Bytes != Bytes)
      continue;
    const Value Compared = Holds ? C.A : C.B;
    const Value Limit = Holds ? C.B : C.A;
    const auto K = Values.asConstant(Limit);
    // A wider unsigned test bounds the same low bytes when the whole
    // interval fits their width. A narrower test needs a separate proof
    // about the high bits and cannot silently wrap an addition.
    if (!K || Values.node(Limit).Aux)
      continue;
    const LowPart Test = lowPart(Compared, Across);
    if (Test.Root != Wanted.Root)
      continue;
    if (Test.Bytes != Bytes &&
        (Image.Format != BinaryFormat::COFF || Image.Arch != Arch::X64 ||
         !Test.Bytes || Test.Bytes > Bytes || Wanted.Offset || Test.Offset ||
         !zeroUpper(Wanted.Root, Test.Bytes)))
      continue;
    const uint64_t Start = (Wanted.Offset - Test.Offset) & Mask;
    const uint64_t Width = *K - (Holds == (C.Opcode == NdOp::INT_LESS));
    const uint64_t Max = Signed ? Mask >> 1 : Mask;
    if (Start > Max || Width > Max - Start ||
        Start + Width >= fast::limits::kMaxJumpTableEntries)
      continue;
    First = Start;
    return Start + Width;
  }
  return std::nullopt;
}

// A mask can discard the sign bit and more besides. Where the guards
// all compare the same loaded byte, intersect their exact domains. A
// remaining negative value cannot index a forward table.
static bool signedByteDomain(const ValueGraph &Values, Value Byte,
                             llvm::ArrayRef<std::pair<Value, bool>> Tests,
                             llvm::SmallVectorImpl<uint32_t> &Cases) {
  struct Comparison {
    NdOp Opcode;
    unsigned Width;
    uint64_t Mask;
    uint64_t Limit;
    bool Left;
    bool Signed;
    bool Holds;

    bool allows(unsigned I) const {
      const uint64_t X =
          (Signed ? uint64_t(llvm::SignExtend64<8>(I)) : I) & Mask;
      return compareLowIntegers(Opcode, Width, Left ? X : Limit,
                                Left ? Limit : X) == Holds;
    }
  };
  llvm::SmallVector<Comparison, 4> Constraints;
  bool CheckNegative = true;
  unsigned Last = INT8_MAX;
  for (auto [Condition, Holds] : Tests) {
    if (auto Known = Values.asConstant(Condition)) {
      if (Values.node(Condition).Aux != ValueGraph::NotAddress ||
          bool(*Known) != Holds)
        return false;
      continue;
    }
    const ValueNode &C = Values.node(Condition);
    if (C.Kind != ValueKind::Operation || C.Size != 1 || C.C != NoValue ||
        (C.Opcode != NdOp::INT_EQUAL && C.Opcode != NdOp::INT_NOTEQUAL &&
         C.Opcode != NdOp::INT_LESS && C.Opcode != NdOp::INT_LESSEQUAL &&
         C.Opcode != NdOp::INT_SLESS && C.Opcode != NdOp::INT_SLESSEQUAL))
      return false;
    const bool Left = Values.isConstant(C.B);
    const Value K = Left ? C.B : C.A;
    Value Input = Left ? C.A : C.B;
    const auto Limit = Values.asConstant(K);
    const unsigned W = Values.node(Input).Size;
    if (!Limit || Values.node(K).Aux != ValueGraph::NotAddress ||
        Values.node(K).Size != W || W <= 1 || W > sizeof(uint64_t))
      return false;
    // An independent parameter guard cannot exclude a particular byte.
    // Keep it in the program, without using it as an index bound.
    if (Values.node(Input).Kind == ValueKind::Entry)
      continue;
    uint64_t Mask = llvm::maskTrailingOnes<uint64_t>(8 * W);
    if (Values.isOperation(Input, NdOp::INT_AND)) {
      const auto &M = Values.node(Input);
      const auto Bits = Values.asConstant(M.B);
      if (!Bits || Values.node(M.B).Aux != ValueGraph::NotAddress ||
          Values.node(M.B).Size != W)
        return false;
      Mask &= *Bits;
      Input = M.A;
    }
    const bool Signed = Values.isOperation(Input, NdOp::INT_SEXT);
    if ((!Signed && !Values.isOperation(Input, NdOp::INT_ZEXT)) ||
        Values.node(Input).A != Byte || Values.node(Input).Size != W)
      return false;
    Constraints.push_back({C.Opcode, W, Mask, *Limit, Left, Signed, Holds});
    const auto &Check = Constraints.back();
    // In either half the two endpoints give the masked minimum and
    // maximum, even if a masked-out bit creates holes in between.
    if (C.Opcode != NdOp::INT_EQUAL && C.Opcode != NdOp::INT_NOTEQUAL &&
        !Check.allows(INT8_MAX + 1) && !Check.allows(UINT8_MAX))
      CheckNegative = false;
    // When all low bits survive, every positive byte above the
    // constant compares the same way as INT8_MAX.
    if ((Mask & INT8_MAX) == INT8_MAX && *Limit < Last &&
        !Check.allows(INT8_MAX))
      Last = unsigned(*Limit);
  }
  if (Constraints.empty())
    return false;
  const auto Possible = [&](unsigned I) {
    return llvm::all_of(Constraints,
                        [I](const Comparison &C) { return C.allows(I); });
  };
  // A fully understood path that may go before slot zero must remain a
  // runtime jump. A less precise upper bound cannot make it safe.
  if (CheckNegative)
    for (unsigned I = INT8_MAX + 1; I <= UINT8_MAX; ++I)
      if (Possible(I))
        return true;
  for (unsigned I = 0; I <= Last; ++I)
    if (Possible(I))
      Cases.push_back(I);
  return true;
}

bool Resolver::signedByteCases(Value Index, uint32_t Block,
                               llvm::SmallVectorImpl<uint32_t> &Cases) {
  llvm::SmallVector<std::pair<Value, bool>, 4> Tests;
  for (unsigned D = 0; D < fast::limits::kMaxGuardChain; ++D) {
    const auto &G = Graph.Blocks[Block];
    if (Block == Graph.Entry || G.Joined || G.PredCount != 1 ||
        G.ExceptionEntry || G.LandingPad)
      return false;
    const uint32_t Pred = Graph.Preds[G.FirstPred];
    const auto &P = Body.Blocks[Pred];
    const auto &Edges = Graph.Blocks[Pred];
    if (!P.Evaluated || Pred == Block || Edges.Joined || Edges.CaseCount ||
        Edges.ExceptionEntry || Edges.LandingPad)
      return false;
    Memo.clear();
    Index = pullBack(Index, Block, Pred, 0);
    if (Index == NoValue)
      return false;
    for (auto &Test : Tests) {
      Test.first = pullBack(Test.first, Block, Pred, 0);
      if (Test.first == NoValue)
        return false;
    }
    const auto Statements = Body.statements(P);
    if (!Statements.empty() &&
        Statements.back().Kind == StatementKind::Branch) {
      if ((Edges.Taken == Block) == (Edges.Next == Block))
        return false;
      Tests.emplace_back(Statements.back().A, Edges.Taken == Block);
    }
    // The index and all guards must agree on one load occurrence.
    // No predicates are taken from before that load.
    if (Values.isOperation(Index, NdOp::INT_SEXT)) {
      const Value Byte = Values.node(Index).A;
      const auto &Source = Values.node(Byte);
      if (!Tests.empty() && Source.Kind == ValueKind::Load && Source.Size == 1)
        return signedByteDomain(Values, Byte, Tests, Cases);
    }
    Block = Pred;
  }
  return false;
}

// A later switch can have the very same selector as an earlier one,
// even after several joins. Use the labels of the incoming edges,
// not the interval between them. Every path must reach a closed switch.
bool Resolver::earlierCases(Value Index, uint32_t Block,
                            llvm::SmallVectorImpl<uint32_t> &Cases) {
  if (Selectors.empty())
    return false;
  llvm::SmallVector<Passed, 8> Work{{Block, Index}};
  for (size_t I = 0; I < Work.size(); ++I) {
    const auto [At, Here] = Work[I];
    const auto &G = Graph.Blocks[At];
    if (At == Graph.Entry || G.ExceptionEntry || !G.PredCount)
      return false;
    uint32_t Previous = NoBlock;
    for (uint32_t Pred : Graph.preds(G)) {
      // All labels from one predecessor are contiguous.
      if (Pred == Previous)
        continue;
      Previous = Pred;
      const auto &P = Graph.Blocks[Pred];
      if (++ProofSteps > fast::limits::kMaxCaseProofSteps ||
          !Body.Blocks[Pred].Evaluated || P.OrderIndex >= G.OrderIndex)
        return false;
      Memo.clear();
      const Value Back = pullBack(Here, At, Pred, 0);
      if (!Back)
        return false;
      if (P.CaseCount &&
          llvm::is_contained(Selectors, std::make_pair(Pred, Back))) {
        if (P.CaseCount > fast::limits::kMaxCaseProofSteps - ProofSteps)
          return false;
        ProofSteps += P.CaseCount;
        for (uint32_t J = 0; J < P.CaseCount; ++J) {
          const uint32_t K = P.FirstCase + J;
          if (Graph.Cases[K] == At)
            Cases.push_back(Graph.CaseIndices[K]);
        }
        continue;
      }
      const Passed Step{Pred, Back};
      if (!llvm::is_contained(Work, Step))
        Work.push_back(Step);
    }
  }
  if (Cases.empty())
    return false;
  llvm::sort(Cases);
  Cases.erase(std::unique(Cases.begin(), Cases.end()), Cases.end());
  return true;
}

// A pointer read from a writable array of records is a runtime target.
// Require both signed bounds on the same row, and the entire selected
// field range to lie in one writable section. Never read the initial
// contents as permanent branch targets.
bool Resolver::mutableRecord(Value Index, uint32_t Block, uint64_t Table) {
  const ValueNode Row = Values.node(Index);
  if (Row.Kind != ValueKind::Operation || Row.Opcode != NdOp::INT_ADD ||
      !Values.isOperation(Row.B, NdOp::INT_MULT) ||
      !Values.isOperation(Row.A, NdOp::INT_SEXT))
    return false;
  const ValueNode Scale = Values.node(Row.B);
  const auto Factor = Values.asConstant(Scale.B);
  if (!Factor || !*Factor || *Factor >= fast::limits::kMaxJumpTableEntries ||
      Scale.A != Row.A || Values.node(Scale.B).Aux)
    return false;
  const Section *Sec = Image.getSectionFor(Table);
  if (!Sec || !Sec->isWritable() || !Sec->isReadable())
    return false;
  Value Key = Values.node(Row.A).A;
  const unsigned Bytes = Values.node(Key).Size;
  if (!Bytes || Bytes >= Registers.AddressBytes)
    return false;
  bool Nonnegative = false;
  std::optional<uint64_t> Limit;
  for (unsigned D = 0; D < fast::limits::kMaxGuardChain; ++D) {
    const auto &G = Graph.Blocks[Block];
    if (Block == Graph.Entry || G.ExceptionEntry || G.PredCount != 1)
      break;
    const uint32_t Pred = Graph.Preds[G.FirstPred];
    const auto &P = Graph.Blocks[Pred];
    if (!Body.Blocks[Pred].Evaluated || P.OrderIndex >= G.OrderIndex)
      break;
    Memo.clear();
    Key = pullBack(Key, Block, Pred, 0);
    if (!Key)
      break;
    const bool Holds = P.Taken == Block;
    Block = Pred;
    const auto Statements = Body.statements(Body.Blocks[Pred]);
    if (P.Next == P.Taken || Statements.empty() ||
        Statements.back().Kind != StatementKind::Branch)
      continue;
    const ValueNode C = Values.node(Statements.back().A);
    if (C.Kind != ValueKind::Operation || C.Opcode != NdOp::INT_SLESSEQUAL ||
        C.B != Key || !Values.isConstant(C.A) || Values.node(C.A).Aux)
      continue;
    const uint64_t K = Values.constantBits(C.A);
    if (Holds && K == 0)
      Nonnegative = true;
    if (!Holds && K && K <= fast::limits::kMaxJumpTableEntries &&
        K < (uint64_t{1} << (8 * Bytes - 1)))
      Limit = K;
    if (Nonnegative && Limit) {
      const uint64_t Last = (*Limit - 1) * (*Factor + 1);
      const uint64_t Available = Sec->Size - (Table - Sec->VA);
      return Last < Available / Registers.AddressBytes;
    }
  }
  return false;
}

bool Resolver::excluded(Value Index, uint64_t Case, uint32_t Block) {
  const LowPart Wanted = lowPart(Index);
  // Follow paths back to a branch that contradicts the candidate, or
  // to a switch that sends it down a different edge. If any path gets
  // through to an entry, a loop or the work limit, keep the refusal.
  llvm::SmallVector<uint32_t, 16> Work{Block};
  for (size_t I = 0; I < Work.size(); ++I) {
    const uint32_t At = Work[I];
    const auto &G = Graph.Blocks[At];
    if (At == Graph.Entry || G.ExceptionEntry || !G.PredCount)
      return false;
    for (uint32_t Pred : Graph.preds(G)) {
      const auto &P = Graph.Blocks[Pred];
      if (++ProofSteps > fast::limits::kMaxCaseProofSteps ||
          !Body.Blocks[Pred].Evaluated || P.OrderIndex >= G.OrderIndex)
        return false;
      const auto Statements = Body.statements(Body.Blocks[Pred]);
      if (!Statements.empty() && P.Next != P.Taken &&
          Statements.back().Kind == StatementKind::Branch) {
        const ValueNode C = Values.node(Statements.back().A);
        if (C.Kind == ValueKind::Operation &&
            (C.Opcode == NdOp::INT_EQUAL || C.Opcode == NdOp::INT_NOTEQUAL ||
             (Image.Format == BinaryFormat::COFF && Image.Arch == Arch::X64 &&
              (C.Opcode == NdOp::INT_LESS ||
               C.Opcode == NdOp::INT_LESSEQUAL)))) {
          const bool Left = Values.isConstant(C.A);
          const Value Limit = Left ? C.A : C.B;
          const Value Tested = Left ? C.B : C.A;
          if (Values.isConstant(Limit) && !Values.node(Limit).Aux) {
            const LowPart Side = lowPart(Tested);
            const unsigned Bytes = Values.node(Tested).Size;
            if (Side.Root == Wanted.Root && Bytes &&
                Bytes <= sizeof(uint64_t) && Side.Bytes == Bytes &&
                Wanted.Bytes >= Bytes) {
              const uint64_t Mask = llvm::maskTrailingOnes<uint64_t>(8 * Bytes);
              const uint64_t Bits = (Case - Wanted.Offset + Side.Offset) & Mask;
              const uint64_t A = Left ? Values.constantBits(Limit) : Bits;
              const uint64_t B = Left ? Bits : Values.constantBits(Limit);
              const bool Taken = C.Opcode == NdOp::INT_EQUAL      ? A == B
                                 : C.Opcode == NdOp::INT_NOTEQUAL ? A != B
                                 : C.Opcode == NdOp::INT_LESS     ? A < B
                                                                  : A <= B;
              if (Taken != (P.Taken == At))
                continue;
            }
          }
        }
      }
      if (P.CaseCount) {
        const auto It = llvm::find_if(
            Selectors, [Pred](const auto &Item) { return Item.first == Pred; });
        if (It != Selectors.end()) {
          const LowPart Other = lowPart(It->second);
          if (Other.Root == Wanted.Root) {
            const unsigned Bytes = std::min(Wanted.Bytes, Other.Bytes);
            const uint64_t Mask = llvm::maskTrailingOnes<uint64_t>(8 * Bytes);
            const uint64_t Pick = (Case - Wanted.Offset + Other.Offset) & Mask;
            bool Possible = false;
            for (uint32_t J = 0; J < P.CaseCount; ++J) {
              const uint32_t K = P.FirstCase + J;
              if (Graph.Cases[K] == At &&
                  (Graph.CaseIndices[K] & Mask) == Pick) {
                Possible = true;
                break;
              }
            }
            if (!Possible)
              continue;
          }
        }
      }
      if (!llvm::is_contained(Work, Pred))
        Work.push_back(Pred);
    }
  }
  return true;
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
  // Selecting the high bits with a logical shift bounds the index even
  // without a branch. Use the width of the shifted operand, before any
  // extension to address width. A variable or signed shift gives no bound.
  if (N.Opcode == NdOp::INT_RIGHT && Values.node(N.A).Size == N.Size) {
    const unsigned Bits = N.Size * 8;
    if (const auto Count = Values.asConstant(N.B);
        Count && *Count && *Count < Bits && Bits <= 64) {
      const auto Last = llvm::maskTrailingOnes<uint64_t>(Bits - *Count);
      if (Last < fast::limits::kMaxJumpTableEntries)
        return Last;
    }
  }
  if (N.Opcode == NdOp::INT_ZEXT)
    return boundByForm(N.A, Depth + 1);
  if (N.Opcode == NdOp::INT_SEXT) {
    const unsigned Bits = Values.node(N.A).Size * 8;
    if (const auto Bound = boundByForm(N.A, Depth + 1);
        Bound && Bits && Bits <= 64 && *Bound < (uint64_t(1) << (Bits - 1)))
      return Bound;
  }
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

// A W comparison and an X address calculation may extract the same field
// independently. All selected bits must lie in the low word. Walk a saved
// comparison input and the index source together so a join cannot pair
// definitions from different incoming edges.
bool Resolver::sameLowWordField(Value Word, Value Wide) {
  if (!Values.isOperation(Wide, NdOp::INT_AND) || Values.node(Wide).Size != 8 ||
      Values.node(Word).Size != 4)
    return false;
  const ValueNode X = Values.node(Wide);
  if (!Values.isOperation(X.A, NdOp::INT_RIGHT))
    return false;
  const ValueNode Shift = Values.node(X.A);
  const auto Mask = Values.asConstant(X.B);
  const auto By = Values.asConstant(Shift.B);
  if (Shift.Size != 8 || !Mask || !llvm::isMask_64(*Mask) || !By || *By >= 32 ||
      *Mask > (uint64_t{UINT32_MAX} >> *By))
    return false;
  const auto Agrees = [&](auto &&Self, Value Tested, Value Input,
                          unsigned Depth) -> bool {
    const ValueNode W = Values.node(Tested), Source = Values.node(Input);
    if (W.Size != 4 || Source.Size != 8)
      return false;
    if (Values.isOperation(Tested, NdOp::INT_AND) &&
        Values.asConstant(W.B) == Mask &&
        Values.isOperation(W.A, NdOp::INT_RIGHT)) {
      const ValueNode Part = Values.node(W.A);
      return Part.Size == 4 && Values.asConstant(Part.B) == By &&
             Part.A == Values.bytes(Input, 0, 4);
    }
    if (Depth >= fast::limits::kMaxGuardChain ||
        !Values.isOperation(Tested, NdOp::SUBBYTES) ||
        Values.asConstant(W.B) != 0 || Source.Kind != ValueKind::Entry)
      return false;
    const ValueNode Saved = Values.node(W.A);
    if (Saved.Kind != ValueKind::Entry || Saved.Size != 8 ||
        Saved.B != Source.B || Saved.B == Graph.Entry)
      return false;
    const Block &G = Graph.Blocks[Saved.B];
    if (G.ExceptionEntry || !G.PredCount)
      return false;
    for (uint32_t Pred : Graph.preds(G)) {
      if (ProofSteps >= fast::limits::kMaxCaseProofSteps ||
          !Body.Blocks[Pred].Evaluated || Pred == Saved.B)
        return false;
      ++ProofSteps;
      const Value Old = atEnd(Pred, Saved.A);
      const Value Before = atEnd(Pred, Source.A);
      if (Values.node(Old).Size != 8 ||
          !Self(Self, Values.bytes(Old, 0, 4), Before, Depth + 1))
        return false;
    }
    return true;
  };
  return Agrees(Agrees, Word, Shift.A, 0);
}

std::optional<uint64_t> Resolver::boundFrom(Value Condition, bool Holds,
                                            Value Index, unsigned Depth) {
  if (Depth > fast::limits::kMaxGuardExpressionDepth)
    return std::nullopt;
  const ValueNode C = Values.node(Condition);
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
  if (!NarrowBits || NarrowBits > 64)
    return std::nullopt;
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
    if (!Bytes || Bytes >= Values.node(Narrow).Size)
      return false;
    if (Fits && *Fits < uint64_t(1) << (Bytes * 8 - (Signs ? 1 : 0)))
      return V == Values.bytes(Narrow, 0, Bytes);
    // A W comparison can guard an X index at a join. The comparison
    // itself clears no bits. Require every reaching definition to have
    // cleared the high word, and keep the all-path guard search.
    return Image.Arch == Arch::AArch64 && !Signs && Bytes == 4 &&
           Values.node(Narrow).Size == 8 && V == Values.bytes(Narrow, 0, 4) &&
           zeroUpper(Narrow, 4);
  };
  auto Is = [&](Value V) {
    if (Whole != NoValue && V == Whole)
      return Wider;
    while (Values.isOperation(V, NdOp::INT_ZEXT))
      V = Values.node(V).A;
    if (V == Narrow || LowOfIndex(V, false) ||
        (Image.Arch == Arch::AArch64 && sameLowWordField(V, Narrow)))
      return Same;
    if (Unwidened != NoValue && V == Unwidened)
      return Unsigned;
    if (!Values.isOperation(V, NdOp::INT_SEXT))
      return Other;
    // The guard and index can sign-extend the same source to different
    // widths. An unsigned test below the sign bit of the tested width
    // excludes every negative source, so both extensions agree.
    if (Unwidened != NoValue && Values.node(V).A == Values.node(Narrow).A &&
        Values.node(V).Size < Values.node(Narrow).Size) {
      UnwidenedSignWeight = uint64_t(1) << (Values.node(V).Size * 8 - 1);
      return Unsigned;
    }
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
  // An index made by shifting a value left by a number is bounded by what
  // bounds that value, shifted alike, while that bound fits.
  if (!Bound && Tested == Other && Values.isOperation(Narrow, NdOp::INT_LEFT)) {
    const ValueNode Shift = Values.node(Narrow);
    const std::optional<uint64_t> By = Values.asConstant(Shift.B);
    if (!By || *By >= NarrowBits)
      return std::nullopt;
    const uint64_t Max = llvm::maskTrailingOnes<uint64_t>(NarrowBits);
    if (const auto Before = boundFrom(Condition, Holds, Shift.A, Depth + 1);
        Before && *Before <= Max >> *By)
      return *Before << *By;
    return std::nullopt;
  }
  // An index made by shifting a value right by a number is bounded by what
  // bounds that value, shifted alike: a compiler may test the value before
  // the shift that makes the index.
  if (!Bound && Tested == Other &&
      Values.isOperation(Narrow, NdOp::INT_RIGHT)) {
    const ValueNode Shift = Values.node(Narrow);
    const std::optional<uint64_t> By = Values.asConstant(Shift.B);
    if (!By || *By >= NarrowBits)
      return std::nullopt;
    if (const auto Before = boundFrom(Condition, Holds, Shift.A, Depth + 1))
      return *Before >> *By;

    // Unsigned ceiling division by a power of two. An alignment mask
    // can clear the exact bits the shift discards. The guarded addition
    // must fit at its own width before it can be used as a maximum.
    const uint64_t Bias = llvm::maskTrailingOnes<uint64_t>(*By);
    const uint64_t Max = llvm::maskTrailingOnes<uint64_t>(NarrowBits);
    Value Sum = Shift.A;
    if (Values.isOperation(Sum, NdOp::INT_AND) &&
        Values.node(Sum).Size == Shift.Size &&
        Values.asConstant(Values.node(Sum).B) == (Max ^ Bias))
      Sum = Values.node(Sum).A;
    // Pulling the index through a predecessor may have combined two
    // additions. Apply the same simplification to the guarded expression.
    const Value Compared = Holds ? C.A : C.B;
    if (Bias && Values.node(Compared).Size == Shift.Size &&
        Values.isOperation(Sum, NdOp::INT_ADD) &&
        Values.operation(NdOp::INT_ADD, Shift.Size, Compared,
                         Values.constant(Bias, Shift.Size)) == Sum) {
      const auto Last = boundFrom(Condition, Holds, Compared, Depth + 1);
      if (Last && *Last <= Max - Bias)
        return (*Last + Bias) >> *By;
    }
  }
  // A choice made by the test itself, or by its opposite, is on this way what
  // it chooses there: code that runs instructions under a condition may give
  // the index's register another value for the ways that do not jump.
  if (!Bound && Tested == Other && Values.isOperation(Narrow, NdOp::SELECT)) {
    const ValueNode Choice = Values.node(Narrow);
    if (Choice.B == NoValue || Choice.C == NoValue)
      return std::nullopt;
    const bool Same = Choice.A == Condition;
    if (!Same && Values.operation(NdOp::BOOL_NOT, 1, Condition) != Choice.A)
      return std::nullopt;
    const Value Arm = Same == Holds ? Choice.B : Choice.C;
    if (const std::optional<uint64_t> Bits = Values.asConstant(Arm))
      return Bits;
    return boundFrom(Condition, Holds, Arm, Depth + 1);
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

std::optional<uint64_t> Resolver::selectorBound(Value Index) {
  const auto Bound = boundByForm(Index, 0);
  if (Bound && *Bound < fast::limits::kMaxJumpTableEntries)
    return Bound;
  // Require a contiguous low field. Keep the ordinary guard search on
  // every incoming path, including paths that bypass a comparison.
  if (const auto Bits = Values.packedComparisonMask(Index);
      Bits && *Bits < fast::limits::kMaxJumpTableEntries &&
      llvm::isMask_64(*Bits))
    return Bits;
  return Bound;
}

bool Resolver::broughtIn(Value V, unsigned Depth) const {
  if (V == NoValue)
    return false;
  if (Depth > fast::limits::kMaxGuardExpressionDepth)
    return true;
  const ValueNode &N = Values.node(V);
  switch (N.Kind) {
  case ValueKind::Entry:
    return true;
  case ValueKind::Load:
    return Values.isStack(N.A);
  case ValueKind::Piece:
    return broughtIn(N.A, Depth + 1) || broughtIn(N.B, Depth + 1);
  case ValueKind::Operation:
    return broughtIn(N.A, Depth + 1) || broughtIn(N.B, Depth + 1) ||
           broughtIn(N.C, Depth + 1);
  default:
    return false;
  }
}

std::optional<uint64_t> Resolver::boundOf(Value Index, uint32_t Block,
                                          bool &Unchecked) {
  // The guards on the ways in may let through less than the index's form
  // does, as a test of a masked value does, and the table holds no more
  // than both let through. The form alone bounds a table no guard search
  // bounds; a mask too wide to bound a table, as one that keeps a
  // register's low word, leaves a guard to.
  const std::optional<uint64_t> ByForm = selectorBound(Index);
  const auto Guarded = [&](Value Tested) {
    std::optional<IndexBound> Best;
    if (ByForm)
      Best = {*ByForm, /*Checked=*/false};
    unsigned Budget = fast::limits::kMaxGuardSteps;
    llvm::SmallVector<Passed, 8> Path;
    LeftOut = false;
    return guardsBack(Tested, Block, {}, Best, {}, Path, Budget);
  };
  std::optional<IndexBound> ByGuards = Guarded(Index);
  // A guard tests the low half of a register that writes of that half clear
  // the rest of: it tests the index where every way there left it so.
  constexpr unsigned Half = sizeof(uint32_t);
  if (!ByGuards && !LeftOut && Values.node(Index).Size == 2 * Half &&
      zeroUpper(Index, Half))
    ByGuards = Guarded(Values.operation(NdOp::INT_ZEXT, 2 * Half,
                                        Values.bytes(Index, 0, Half)));
  Unchecked = !LeftOut && (!ByGuards || !ByGuards->Checked);
  if (LeftOut)
    return std::nullopt;
  if (ByGuards)
    return ByGuards->Most;
  if (ByForm && *ByForm < fast::limits::kMaxJumpTableEntries)
    return ByForm;
  if (const auto Bound = boundBySources(Index))
    return Bound;
  if (LeftOut)
    return std::nullopt;
  // A kernel may dispatch twice on one masked selector. A later switch
  // can be beyond the guard walk, with just a W copy of a saved X register.
  // Require one reaching definition through all joins. Zero extension and
  // taking low bytes can only shrink the selected unsigned range.
  if (Image.Arch == Arch::AArch64 && Image.AArch64LinuxKernel &&
      Image.BytePatchRanges.empty() && !Image.IsRelocatable) {
    Value V = Index;
    for (unsigned I = 0; I < fast::limits::kMaxGuardExpressionDepth; ++I) {
      V = definition(V);
      const ValueNode &N = Values.node(V);
      if (N.Kind != ValueKind::Operation)
        break;
      if (N.Opcode == NdOp::INT_AND) {
        if (const auto Bits = Values.asConstant(N.B);
            Bits && !Values.node(N.B).Aux && llvm::isMask_64(*Bits) &&
            *Bits < fast::limits::kMaxJumpTableEntries)
          return Bits;
        break;
      }
      if (N.Opcode != NdOp::INT_ZEXT &&
          !(N.Opcode == NdOp::SUBBYTES && Values.asConstant(N.B) == 0))
        break;
      V = N.A;
    }
  }
  return std::nullopt;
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
    AskedResults = true;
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
                         std::optional<IndexBound> &Best,
                         llvm::SmallVectorImpl<uint64_t> &Excluded) {
  const auto Tighten = [&](std::optional<uint64_t> Bound) {
    if (Bound && (!Best || *Bound < Best->Most))
      Best = {*Bound, /*Checked=*/true};
    return Bound.has_value();
  };
  if (Tighten(boundFrom(Test.Condition, Test.Holds, Index)))
    return true;
  const ValueNode &C = Values.node(Test.Condition);
  if (C.Kind != ValueKind::Operation)
    return false;
  // A checked unsigned bound below the sign bit proves the index is
  // nonnegative. A signed comparison with a nonnegative constant can then
  // repeat or tighten it. On n32 the guard and the table address can sign
  // extend the very same byte to different widths.
  if (Best && Best->Checked &&
      (C.Opcode == NdOp::INT_SLESS || C.Opcode == NdOp::INT_SLESSEQUAL)) {
    const auto TestsIndex = [&](Value V) {
      if (V == Index)
        return true;
      if (!Values.isOperation(V, NdOp::INT_SEXT) ||
          !Values.isOperation(Index, NdOp::INT_SEXT))
        return false;
      const Value Source = Values.node(Index).A;
      return Values.node(V).A == Source &&
             Values.node(Source).Size < Values.node(Index).Size &&
             Values.node(Source).Size < Values.node(V).Size;
    };
    const bool IndexLeft = TestsIndex(C.A);
    if (IndexLeft || TestsIndex(C.B)) {
      const Value Limit = IndexLeft ? C.B : C.A;
      const auto K = Values.asConstant(Limit);
      const unsigned Bytes = Values.node(Index).Size;
      const unsigned Tested = Values.node(IndexLeft ? C.A : C.B).Size;
      if (!K || !Bytes || Bytes > sizeof(uint64_t) || !Tested ||
          Tested > sizeof(uint64_t) || Values.node(Limit).Size != Tested ||
          !llvm::isUIntN(8 * Bytes - 1, Best->Most) ||
          !llvm::isUIntN(8 * Tested - 1, *K))
        return false;
      const bool Inclusive = (C.Opcode == NdOp::INT_SLESSEQUAL) == Test.Holds;
      // A stricter lower bound would remove cases at the start of the table.
      if (IndexLeft != Test.Holds)
        return Inclusive && *K == 0;
      if (!Inclusive && !*K)
        return false;
      return Tighten(*K - !Inclusive);
    }
  }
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
  // A joined register tested against zero may carry a comparison made
  // separately on each incoming edge. Read it there with that edge's
  // choice of index before discarding it as an unrelated equality.
  const bool MayCarryTest =
      *K == 0 && Values.node(Side).Kind == ValueKind::Entry;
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
      if (AtMost(Side, *K) == std::optional<uint64_t>(*K)) {
        Excluded.push_back(*K);
        return true;
      }
    return !MayCarryTest;
  }
  if (Tighten(AtMost(Side, *K)))
    return true;
  const ValueNode &S = Values.node(Side);
  if (S.Kind != ValueKind::Operation)
    return !MayCarryTest;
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

std::optional<Resolver::IndexBound> Resolver::guardsBack(
    Value Index, uint32_t Block, llvm::SmallVector<Guard, 4> Pending,
    std::optional<IndexBound> Best, llvm::SmallVector<uint64_t, 4> Excluded,
    llvm::SmallVectorImpl<Passed> &Path, unsigned &Budget) {
  // Each branch passed on the way back either bounds the index, or tests
  // something the index does not come from, or is carried further back
  // until the block before shows which: a test of the index that is not
  // understood might be the tighter one, and a table read past its end
  // names code that is not its cases. Every way into a block that several
  // lead to must bound it, and a bound too large for a table is none.
  const fast::Block &G = Graph.Blocks[Block];
  LeftOut |= G.Joined && broughtIn(Index, 0);
  if (G.PredCount == 0 || Path.size() >= fast::limits::kMaxGuardChain)
    return std::nullopt;
  Path.push_back({Block, Index});
  const auto Leave = llvm::scope_exit([&] { Path.pop_back(); });
  std::optional<IndexBound> Largest;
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
    std::optional<IndexBound> Bound = Best;
    llvm::SmallVector<uint64_t, 4> Ruled(Excluded.begin(), Excluded.end());
    if (const std::optional<uint64_t> ByForm = selectorBound(Back);
        ByForm && (!Bound || *ByForm < Bound->Most))
      Bound = {*ByForm, /*Checked=*/false};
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
    if (!Bound || Bound->Most >= fast::limits::kMaxJumpTableEntries || Open)
      Bound = guardsBack(Back, Pred, Still, Bound, Ruled, Path, Budget);
    if (!Bound)
      return std::nullopt;
    // Values ruled out at the top of the bound lower it.
    while (Bound->Most && llvm::is_contained(Ruled, Bound->Most))
      Bound = {Bound->Most - 1, /*Checked=*/true};
    // The way that lets the most through decides, and one no guard is on
    // before one that a guard bounds as far.
    if (!Largest || Bound->Most > Largest->Most ||
        (Bound->Most == Largest->Most && !Bound->Checked))
      Largest = Bound;
  }
  // Every way came back around a loop: none lets a value through.
  return Largest ? Largest : IndexBound{0, /*Checked=*/true};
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
  if (const std::optional<uint64_t> Entry = objectNumber(Image, At, Bytes))
    return Entry;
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

std::optional<uint64_t> Resolver::destinationOf(const JumpTableShape &Shape,
                                                va_t At, bool &Settled) const {
  if (Shape.Entries == JumpTableShape::Entry::Place)
    return At & llvm::maskTrailingOnes<uint64_t>(Registers.AddressBytes * 8);
  if (Shape.Entries != JumpTableShape::Entry::Address) {
    const std::optional<uint64_t> Entry = offsetEntry(At, Shape.EntryBytes);
    if (!Entry)
      return std::nullopt;
    if (Shape.Entries == JumpTableShape::Entry::SignedWordOffset)
      return uint32_t(Shape.Base + *Entry);
    const uint64_t Offset = Shape.Entries == JumpTableShape::Entry::SignedOffset
                                ? static_cast<uint64_t>(llvm::SignExtend64(
                                      *Entry, Shape.EntryBytes * 8))
                                : *Entry;
    return (Shape.Base + (Offset << Shape.Shift)) &
           llvm::maskTrailingOnes<uint64_t>(Registers.AddressBytes * 8);
  }
  // PE DIR64 entries may name cases inside the current function.
  // The ordinary code-pointer reader authenticates callable entries.
  if (Image.Format == BinaryFormat::COFF && Registers.AddressBytes == 8)
    return readImmutablePE64JumpTableTarget(Image, At);
  if (Image.Format == BinaryFormat::COFF && Image.Arch == Arch::X86 &&
      Image.Bits == Bitness::Bits32 && Image.LoadsAtLinkAddress &&
      !Image.IsRelocatable && Image.BaseRelocations.empty() &&
      At <= UINT32_MAX - 3) {
    // A fixed image needs no HIGHLOW record. The raw word is only
    // a branch destination, never a callable identity or a constant
    // to preserve when rebasing.
    size_t Remaining = fast::limits::kMaxTableEntryReadWork;
    const auto Case = readImmutableBranchScalar(Image, At, 4, &Remaining);
    if (Case && readImmutableCodeBytes(Image, *Case, 1))
      return *Case;
    return std::nullopt;
  }
  if (const std::optional<va_t> Pointer =
          readImmutableImageCodePointer(Image, At))
    return *Pointer;
  size_t Work = 0;
  if (const std::optional<va_t> Case = readImmutablePE32JumpTableTarget(
          Image, At, Work, fast::limits::kMaxTableEntryReadWork))
    return *Case;
  // The loader's reader takes no ELF image: the entry is the address its
  // slot holds for good.
  std::optional<uint64_t> Slot = objectCodePointer(Image, At);
  if (!Slot)
    Slot = settledAddress(Image, Names.RelocatedAt, Names.RelativeAt, At,
                          Shape.EntryBytes);
  Settled = Slot.has_value();
  return Slot;
}

std::optional<va_t> Resolver::functionHeldAt(va_t Slot) const {
  std::optional<uint64_t> Held = readImmutableImageCodePointer(Image, Slot);
  // The loader's reader takes no ELF image.
  if (!Held)
    Held = objectCodePointer(Image, Slot);
  if (!Held)
    Held = settledAddress(Image, Names.RelocatedAt, Names.RelativeAt, Slot,
                          Registers.AddressBytes);
  if (!Held)
    return std::nullopt;
  const va_t Entry = *Held & ~Registers.JumpClears;
  return Names.Functions.count(Entry) ? std::optional(Entry) : std::nullopt;
}

bool Resolver::mayLeadBack() {
  if (!LeadsBack) {
    llvm::SmallVector<va_t, 32> Reached;
    for (const fast::Block &G : Graph.Blocks)
      if (G.Count)
        Reached.push_back(Function.Instructions[G.First].Address);
    LeadsBack = !Names.Labels ||
                Names.Labels->mayLeadInto(FunctionEntry, Reached, Registers);
  }
  return *LeadsBack;
}

bool Resolver::holdsFunctions(const JumpTableShape &Shape, uint64_t First,
                              std::optional<uint64_t> Last, bool Checked) {
  const std::optional<va_t> End = openTables().codeEnd();
  if (!End)
    return false;
  uint64_t Count = Last ? *Last - First + 1 : UINT64_MAX;
  if (!Checked)
    Count = std::min(Count, fast::limits::kMaxFunctionsReadOfATable);
  uint64_t Functions = 0;
  for (uint64_t I = First; I - First < Count; ++I) {
    const va_t At = Shape.Table + I * Shape.EntryBytes;
    // The loader puts the address of a symbol there: no place inside a
    // function has one.
    if (Image.isELF() && llvm::binary_search(Names.RelocatedAt, At) &&
        !llvm::binary_search(Names.RelativeAt, At)) {
      ++Functions;
      continue;
    }
    bool Settled = false;
    std::optional<uint64_t> Entry = destinationOf(Shape, At, Settled);
    // What the program may write there later is another function as well: a
    // label it could store would be a word of the image or an address its
    // own code makes, and those stand in the table it starts with.
    if (!Entry)
      Entry = initialBytes(Image, At, Shape.EntryBytes);
    // An operation the program does not have.
    if (Entry && *Entry == 0)
      continue;
    const va_t To = Entry ? *Entry & ~Registers.JumpClears : InvalidVA;
    if (To > FunctionEntry && To < *End)
      return false;
    if (!Entry || !Names.functionAt(To)) {
      if (Checked)
        return false;
      break;
    }
    ++Functions;
  }
  return Functions >= fast::limits::kMinUnguardedTableEntries;
}

std::optional<OpenTable> Resolver::readOpenTable(const JumpTableShape &Shape,
                                                 std::optional<uint64_t> Mask) {
  // The index has no more values than its bytes, and what widens them with
  // zeros adds none.
  Value Narrow = Shape.Index;
  while (Values.isOperation(Narrow, NdOp::INT_ZEXT))
    Narrow = Values.node(Narrow).A;
  constexpr uint64_t Most = fast::limits::kMaxJumpTableEntries;
  uint64_t Limit = Mask ? *Mask + 1 : Most + 1;
  if (const unsigned Bits = Values.node(Narrow).Size * 8; Bits && Bits < 64)
    Limit = std::min(Limit, uint64_t(1) << Bits);
  Limit = std::min(Limit, Most + 1);
  std::optional<OpenTable> Table =
      openTables().read(Shape, Limit, [&](va_t At) -> std::optional<va_t> {
        bool Settled = false;
        return destinationOf(Shape, At, Settled);
      });
  if (Table && Table->Entries > Most)
    return std::nullopt;
  return Table;
}

// A return dispatcher pops the saved PC, then adds a signed offset
// from a table relative to that very PC. The caller supplies the base.
// Retain the expression and both reads without inferring a call signature.
bool Resolver::returnRelative(Value Destination, Value StackPointer) const {
  const unsigned Word = Registers.AddressBytes;
  if (!StackPointer || !Values.isStack(StackPointer) ||
      Values.stackAfter(StackPointer) ||
      Values.stackOffset(StackPointer) != Word ||
      !Values.isOperation(Destination, NdOp::INT_ADD))
    return false;
  const ValueNode D = Values.node(Destination);
  const ValueNode PC = Values.node(D.A);
  if (PC.Kind != ValueKind::Load || PC.Aux || PC.Size != Word ||
      !Values.isStack(PC.A) || Values.stackOffset(PC.A) ||
      Values.stackAfter(PC.A) || !Values.isOperation(D.B, NdOp::INT_SEXT))
    return false;
  const ValueNode Offset = Values.node(Values.node(D.B).A);
  if (Offset.Kind != ValueKind::Load || Offset.Aux || Offset.Size != 4 ||
      !Values.isOperation(Offset.A, NdOp::INT_ADD))
    return false;
  // A displacement may be added to the saved PC first, or after
  // combining it with the scaled index.
  ValueNode Address = Values.node(Offset.A);
  if (Values.isConstant(Address.B) &&
      Values.isOperation(Address.A, NdOp::INT_ADD))
    Address = Values.node(Address.A);
  const ValueNode Base = Values.node(Address.A);
  const ValueNode Scaled = Values.node(Address.B);
  return (Address.A == D.A ||
          (Base.Kind == ValueKind::Operation && Base.Opcode == NdOp::INT_ADD &&
           Base.A == D.A && Values.isConstant(Base.B))) &&
         Scaled.Kind == ValueKind::Operation &&
         Scaled.Opcode == NdOp::INT_MULT &&
         Values.asConstant(Scaled.B) == Offset.Size;
}

// A vector move reads two pointers at once: \p V is one of them, a complete
// lane of a single load.
bool Resolver::packedPointer(Value V) {
  const unsigned Word = Registers.AddressBytes;
  const ValueNode Extract = Values.node(definition(V));
  if (Extract.Kind != ValueKind::Operation ||
      Extract.Opcode != NdOp::SUBBYTES || Extract.Size != Word)
    return false;
  const auto Offset = Values.asConstant(Extract.B);
  const ValueNode Load = Values.node(Extract.A);
  return Offset && (*Offset == 0 || *Offset == Word) &&
         Load.Kind == ValueKind::Load && !Load.Aux && Load.Size == 2 * Word &&
         !Values.isConstant(Load.A) && !scalesIndex(Load.A, 0);
}

// Follow a row counter from the dispatch back to its loop header. The
// cursor there points one row ahead. The edge that continues the loop
// tests the key at the new row and every path around it advances both
// induction variables exactly once, including any delay-slot updates.
bool Resolver::scansRecords(Value Index, uint32_t Block, va_t Table) {
  const unsigned Word = Registers.AddressBytes;
  const unsigned Stride = 2 * Word;
  const auto Row = Values.node(Index);
  if (Row.Kind != ValueKind::Entry || Row.Size != Word || Row.B != Block)
    return false;
  const auto IsEntry = [&](Value V, uint32_t Id, uint32_t Cell) {
    const auto &N = Values.node(V);
    return N.Kind == ValueKind::Entry && N.A == Cell && N.B == Id &&
           N.Size == Word;
  };
  const auto Available = [&](uint32_t Id) {
    const auto &G = Graph.Blocks[Id];
    return Id != Graph.Entry && G.PredCount && !G.ExceptionEntry && !G.Joined &&
           !G.LandingPad && Body.Blocks[Id].Evaluated;
  };
  unsigned Steps = 0;
  uint32_t Header = Block;
  while (Available(Header) && Graph.Blocks[Header].PredCount == 1) {
    const uint32_t Pred = Graph.preds(Graph.Blocks[Header]).front();
    if (++Steps > fast::limits::kMaxGuardSteps ||
        !Body.Blocks[Pred].Evaluated ||
        !IsEntry(atEnd(Pred, Row.A), Pred, Row.A))
      return false;
    Header = Pred;
  }
  if (!Available(Header) || Graph.Blocks[Header].PredCount != 2)
    return false;
  const auto In = Graph.preds(Graph.Blocks[Header]);
  uint32_t Start = In[0], Back = In[1];
  if (!Body.Blocks[Start].Evaluated || !Body.Blocks[Back].Evaluated)
    return false;
  if (Values.asConstant(atEnd(Start, Row.A)) != 0)
    std::swap(Start, Back);
  if (Values.asConstant(atEnd(Start, Row.A)) != 0 || !Available(Back))
    return false;
  const auto &G = Graph.Blocks[Back];
  const auto Tests = Body.statements(Body.Blocks[Back]);
  if (G.Taken == G.Next || G.CaseCount || Tests.empty() ||
      Tests.back().Kind != StatementKind::Branch)
    return false;
  const auto Test = Values.node(Tests.back().A);
  if (Test.Kind != ValueKind::Operation ||
      !((Test.Opcode == NdOp::INT_EQUAL && G.Next == Header) ||
        (Test.Opcode == NdOp::INT_NOTEQUAL && G.Taken == Header)) ||
      Values.asConstant(Test.B) != 0)
    return false;
  const auto Key = Values.node(Test.A);
  if (Key.Kind != ValueKind::Load || Key.Aux || Key.Size != Word)
    return false;
  const auto Address = lowPart(Key.A, /*AcrossBlocks=*/false);
  const auto Cursor = Values.node(Address.Root);
  if (Address.Bytes != Word || Cursor.Kind != ValueKind::Entry ||
      Cursor.B != Back || Cursor.Size != Word || Cursor.A == Row.A ||
      ((Address.Offset + Stride) &
       llvm::maskTrailingOnes<uint64_t>(8 * Word)) ||
      Values.asConstant(atEnd(Start, Cursor.A)) != Table + Stride)
    return false;

  // A word increment on n64 sign-extends its result. The counter starts at
  // zero and reaches at most the sentinel, which fits in a signed word.
  const auto Advance = [&](uint32_t Id, uint32_t Cell, unsigned By,
                           bool &Done) {
    Value V = atEnd(Id, Cell);
    if (IsEntry(V, Id, Cell))
      return true;
    if (Done)
      return false;
    Done = true;
    const bool Narrow = Cell == Row.A && Word > sizeof(uint32_t) &&
                        Values.isOperation(V, NdOp::INT_SEXT);
    if (Values.node(V).Size != Word)
      return false;
    if (Narrow)
      V = Values.node(V).A;
    const auto &Add = Values.node(V);
    if (!Values.isOperation(V, NdOp::INT_ADD) ||
        Add.Size != (Narrow ? sizeof(uint32_t) : Word) ||
        Values.asConstant(Add.B) != By || Values.node(Add.B).Aux)
      return false;
    if (!Narrow)
      return IsEntry(Add.A, Id, Cell);
    const auto &Low = Values.node(Add.A);
    return Values.isOperation(Add.A, NdOp::SUBBYTES) &&
           Values.asConstant(Low.B) == 0 && Low.Size == sizeof(uint32_t) &&
           IsEntry(Low.A, Id, Cell);
  };
  struct Step {
    uint32_t Id;
    bool RowAdvanced, CursorAdvanced;
    bool operator==(const Step &) const = default;
  };
  llvm::SmallVector<Step, 8> Work{{Back, false, false}};
  for (size_t I = 0; I < Work.size(); ++I) {
    auto [Id, R, C] = Work[I];
    if (!Available(Id) || !Advance(Id, Row.A, 1, R) ||
        !Advance(Id, Cursor.A, Stride, C))
      return false;
    if (Id == Header) {
      if (!R || !C)
        return false;
      continue;
    }
    for (uint32_t Pred : Graph.preds(Graph.Blocks[Id])) {
      if (++Steps > fast::limits::kMaxGuardSteps ||
          Graph.Blocks[Pred].OrderIndex >= Graph.Blocks[Id].OrderIndex)
        return false;
      const Step Previous{Pred, R, C};
      if (!llvm::is_contained(Work, Previous))
        Work.push_back(Previous);
    }
  }
  return true;
}

// A tail transfer must restore the incoming link register. Require one
// whole save, outside each callee's outgoing argument area. Check the
// array's extent using the actual arguments to qsort, independently of
// whether the sort runs on each invocation.
std::optional<uint64_t> Resolver::sortedRecordCount(const Statement &Jump,
                                                    va_t Table) {
  const unsigned Word = Registers.AddressBytes, Stride = 2 * Word;
  const auto Link =
      Values.node(definition(atEnd(Jump.Block, Registers.LinkRegister)));
  if (Link.Kind != ValueKind::Load || Link.Aux || Link.Size != Word ||
      !Values.isStack(Link.A) || Values.stackAfter(Link.A) ||
      Values.stackOffset(Link.A) > -int64_t(Word))
    return std::nullopt;
  const int64_t Offset = Values.stackOffset(Link.A);
  const auto Mask = llvm::maskTrailingOnes<uint64_t>(8 * Word);
  bool Saved = false;
  va_t NextWrite = InvalidVA;
  uint64_t Count = 0;
  for (const auto &S : Body.Statements) {
    if (++ProofSteps > fast::limits::kMaxCaseProofSteps)
      return std::nullopt;
    if (S.Kind == StatementKind::Store) {
      if (S.Space || !S.Size)
        return std::nullopt;
      if (!Values.isStack(S.A)) {
        const auto At = Values.asConstant(S.A);
        if (!At || *At > Mask - S.Size)
          return std::nullopt;
        if (*At + S.Size > Table)
          NextWrite = std::min(NextWrite, *At);
        continue;
      }
      if (Values.stackAfter(S.A))
        return std::nullopt;
      if (!frameSlotsOverlap(Values.stackOffset(S.A), S.Size, Offset, Word))
        continue;
      const auto &Source = Values.node(S.B);
      if (Saved || S.A != Link.A || S.Size != Word || S.Block != Graph.Entry ||
          Source.Kind != ValueKind::Entry ||
          Source.A != Registers.LinkRegister || Source.B != Graph.Entry ||
          Source.Size != Word)
        return std::nullopt;
      Saved = true;
      continue;
    }
    if (S.Kind != StatementKind::Call) {
      if (S.ChangesMemory || S.Kind == StatementKind::Gap)
        return std::nullopt;
      continue;
    }
    const auto *Name = S.ThroughSlot ? Names.importAt(S.Target) : nullptr;
    const auto Args = Body.operands(S);
    if (!Name || S.A || S.StackArguments || Args.empty() ||
        !Values.isStack(Args.back()) || Values.stackAfter(Args.back()) ||
        Offset < INT64_MIN + Registers.StackArgumentsFrom ||
        Values.stackOffset(Args.back()) > Offset - Registers.StackArgumentsFrom)
      return std::nullopt;
    if (libc::writesNoMemory(*Name))
      continue;
    constexpr unsigned SortArguments = 4;
    constexpr uint16_t Written =
        llvm::maskTrailingOnes<uint16_t>(SortArguments);
    if (*Name != "qsort" || Count || Args.size() <= SortArguments ||
        (S.ArgumentsWritten & Written) != Written ||
        Values.asConstant(Args[0]) != Table ||
        Values.asConstant(Args[2]) != Stride || !Values.isConstant(Args[3]) ||
        !Names.functionAt(Values.constantBits(Args[3])))
      return std::nullopt;
    Count = Values.asConstant(Args[1]).value_or(0);
    if (Count < fast::limits::kMinUnguardedTableEntries ||
        Count > fast::limits::kMaxJumpTableEntries)
      return std::nullopt;
  }
  const uint64_t Bytes = Stride * (Count + 1);
  if (!Saved || !Count || Table > Mask - Bytes || NextWrite < Table + Bytes)
    return std::nullopt;
  return Count;
}

// The initialized key and callback pairs establish the role of a writable
// table. Keep the actual load and its index. Sorting can change the order.
bool Resolver::sortedCallbacks(const Statement &Jump, Value Destination) {
  const unsigned Word = Registers.AddressBytes;
  const auto Target = Values.node(Destination);
  if (Target.Kind != ValueKind::Load || Target.Aux || Target.Size != Word ||
      !isMIPS(Image.Arch) || !Image.isELF() || Image.IsRelocatable || !Word ||
      Word != Image.getPointerSize() || Registers.LinkRegister == UINT32_MAX ||
      !Body.Unknowns.empty() || Graph.Blocks[Graph.Entry].PredCount)
    return false;
  const unsigned Stride = 2 * Word;
  Value Index = NoValue;
  uint64_t Field = 0;
  if (!matchScaledIndex(Values, Target.A, Word, Stride, Index, Field) ||
      Field < Word || Field % Word)
    return false;
  const va_t Table = Field - Word;
  const Section *Sec = Image.getSectionFor(Table);
  if (!Sec || !Sec->isWritable() || !Sec->isReadable() || Sec->isExecutable())
    return false;
  const auto Count = sortedRecordCount(Jump, Table);
  if (!Count || Stride * (*Count + 1) > Sec->Size - (Table - Sec->VA) ||
      !scansRecords(Index, Jump.Block, Table))
    return false;
  const va_t Sentinel = Table + *Count * Stride;
  const auto End = openTables().codeEnd();
  const auto Initial = [&](va_t Slot) {
    return initialAddress(Image, Names.RelocatedAt, Names.RelativeAt, Slot,
                          Word);
  };
  for (va_t At = Table; At != Sentinel; At += Stride) {
    if (!Image.DataPtrRelocSlots.contains(At) ||
        !Image.CodePtrRelocSlots.contains(At + Word) ||
        !llvm::binary_search(Names.RelativeAt, At) ||
        !llvm::binary_search(Names.RelativeAt, At + Word) ||
        Names.importAt(At) || Names.importAt(At + Word))
      return false;
    const auto Key = Initial(At);
    const auto Fn = Initial(At + Word);
    if (!Key || !*Key || !Image.getSegmentFor(*Key) || !Fn ||
        (End && *Fn >= FunctionEntry && *Fn < *End) ||
        Function.indexOf(*Fn) != UINT32_MAX || !Names.functionAt(*Fn) ||
        !Image.isCodeRange(*Fn, 1))
      return false;
  }
  for (va_t At = Sentinel; At != Sentinel + Stride; At += Word)
    if (Initial(At) != 0 || llvm::binary_search(Names.RelocatedAt, At) ||
        Names.importAt(At))
      return false;
  return true;
}

bool Resolver::isCalleePointer(Value V, uint32_t Block) {
  // Every way to here has to bring one. What a register held where a block
  // starts is asked once: the way back around a loop, and a second way
  // through one block, bring nothing else.
  llvm::SmallVector<std::pair<Value, uint32_t>, 8> Work{{V, Block}};
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 8> Asked;
  for (unsigned Steps = 0; !Work.empty();) {
    if (++Steps > fast::limits::kMaxCalleePointerSteps)
      return false;
    const auto [Here, In] = Work.pop_back_val();
    const ValueNode N = Values.node(Here);
    switch (N.Kind) {
    case ValueKind::Result:
      continue;
    case ValueKind::Clobbered:
      // The listing also uses fresh unknowns for skipped writes. These
      // provide no evidence of a call or a callee address.
      if (Body.Statements[N.A].Kind == StatementKind::Gap)
        return false;
      FromCallClobber = true;
      continue;
    case ValueKind::Constant:
      // The address of another function.
      if (Values.constantBits(Here) == FunctionEntry ||
          !Names.functionAt(Values.constantBits(Here)))
        return false;
      continue;
    case ValueKind::Load: {
      // One of several pointers an index selects may be a label of a table,
      // where the function has any.
      if (N.Aux != 0 || (scalesIndex(N.A, 0) &&
                         (N.Size != Registers.AddressBytes || mayLeadBack())))
        return false;
      const std::optional<uint64_t> Slot = Values.asConstant(N.A);
      // A fixed slot: an import's, one the program can change, or one that
      // holds another function's address for good.
      if (!Slot || Names.importAt(*Slot) ||
          !Image.readOnlyAfterRelocations(*Slot, Registers.AddressBytes))
        continue;
      const std::optional<va_t> Fixed = functionHeldAt(*Slot);
      if (!Fixed || *Fixed == FunctionEntry)
        return false;
      continue;
    }
    case ValueKind::Operation:
      // One of two of them, or one the program keeps encoded.
      if (N.Opcode == NdOp::SELECT && N.B != NoValue && N.C != NoValue) {
        Work.emplace_back(N.B, In);
        Work.emplace_back(N.C, In);
        continue;
      }
      if (!encodedPointer(Here))
        return false;
      continue;
    case ValueKind::Entry: {
      if (N.B != In)
        return false;
      if (In == Graph.Entry || llvm::is_contained(Asked, std::pair(In, N.A)))
        continue;
      const fast::Block &G = Graph.Blocks[In];
      if (G.PredCount == 0 || G.ExceptionEntry)
        return false;
      Asked.emplace_back(In, N.A);
      for (uint32_t Pred : Graph.preds(G)) {
        if (!Body.Blocks[Pred].Evaluated)
          return false;
        Work.emplace_back(atEnd(Pred, N.A), Pred);
      }
      continue;
    }
    default:
      return false;
    }
  }
  return true;
}

bool Resolver::encodedPointer(Value V) const {
  // Exclusive or of a word the program can change with another one, however
  // the bits are turned besides; no address of the image takes part.
  bool Keyed = false;
  llvm::SmallVector<Value, 8> Work{V};
  for (unsigned Steps = 0; !Work.empty();) {
    if (++Steps > fast::limits::kMaxEncodedPointerValues)
      return false;
    const Value Here = Work.pop_back_val();
    const ValueNode &N = Values.node(Here);
    switch (N.Kind) {
    case ValueKind::Constant:
      if (N.Aux == ValueGraph::IsAddress)
        return false;
      continue;
    case ValueKind::Load: {
      const std::optional<uint64_t> Slot = Values.asConstant(N.A);
      if (!Slot ||
          (N.Aux == 0 && Image.readOnlyAfterRelocations(*Slot, N.Size)))
        return false;
      continue;
    }
    case ValueKind::Operation:
      switch (N.Opcode) {
      case NdOp::INT_XOR:
        Keyed |= !Values.isConstant(N.A) && !Values.isConstant(N.B);
        break;
      case NdOp::INT_AND:
      case NdOp::INT_OR:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_LEFT:
      case NdOp::INT_RIGHT:
      case NdOp::INT_ZEXT:
      case NdOp::SUBBYTES:
        break;
      default:
        return false;
      }
      Work.push_back(N.A);
      if (N.B != NoValue)
        Work.push_back(N.B);
      continue;
    default:
      return false;
    }
  }
  return Keyed;
}

bool Resolver::offsets(Value V, llvm::SmallVectorImpl<uint64_t> &Out,
                       unsigned Depth) {
  if (Depth >= fast::limits::kMaxGuardExpressionDepth)
    return false;
  const ValueNode N = Values.node(definition(V));
  if (N.Kind != ValueKind::Operation || N.Size > sizeof(uint64_t))
    return false;
  switch (N.Opcode) {
  case NdOp::INT_AND: {
    const auto Mask = Values.asConstant(N.B);
    if (!Mask || Values.node(N.B).Aux ||
        *Mask >= fast::limits::kMaxJumpTableEntries)
      return false;
    for (uint64_t I = 0; I <= *Mask; ++I)
      if ((I & *Mask) == I)
        Out.push_back(I);
    return true;
  }
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_LEFT:
  case NdOp::SUBBYTES:
    if (!Values.isConstant(N.B) || Values.node(N.B).Aux)
      return false;
    break;
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::INT_NEG2:
    break;
  default:
    return false;
  }
  if (!offsets(N.A, Out, Depth + 1))
    return false;
  const unsigned Size = Values.node(N.A).Size;
  for (uint64_t &I : Out) {
    const auto Result = Values.asConstant(
        Values.operation(N.Opcode, N.Size, Values.constant(I, Size), N.B));
    if (!Result)
      return false;
    I = *Result;
  }
  return true;
}

bool Resolver::codeOffsets(Value Destination, ResolvedJump &Jump) {
  const Value Source = definition(Destination);
  const ValueNode N = Values.node(Source);
  if (N.Kind != ValueKind::Operation ||
      (N.Opcode != NdOp::INT_ADD && N.Opcode != NdOp::INT_SUB))
    return false;
  const bool Subtract = N.Opcode == NdOp::INT_SUB;
  const Value Base = Subtract ? N.A : N.B;
  const Value By = Subtract ? N.B : N.A;
  if (!Values.isConstant(Base) ||
      Values.node(Base).Aux != ValueGraph::IsAddress ||
      !Image.isCodeRange(Values.constantBits(Base), 1))
    return false;
  llvm::SmallVector<uint64_t, 16> Bytes;
  const bool Closed = offsets(By, Bytes, 0);
  if (!Closed) {
    // With no upper bound, retain the computed transfer for all offsets
    // outside the forward code between the jump and a known branch join.
    // Do not search for a plausible end in the bytes that happen to follow.
    const ValueNode Shift = Values.node(By);
    if (Image.Format != BinaryFormat::COFF || Source != Destination ||
        Shift.Kind != ValueKind::Operation || Shift.Opcode != NdOp::INT_LEFT ||
        Shift.Size != Registers.AddressBytes || Shift.C)
      return false;
    const auto Count = Values.asConstant(Shift.B);
    if (!Count || !*Count || *Count >= Registers.AddressBytes * 8)
      return false;
    const uint64_t Stride = uint64_t(1) << *Count;
    const va_t Start = Values.constantBits(Base);
    const va_t At = Body.Statements[Jump.Statement].Address;
    if (Start <= At)
      return false;
    va_t End = InvalidVA, Next = InvalidVA;
    for (const ExploredInstruction &I : Function.Instructions) {
      if (I.Address == At) {
        Next = At + I.Size;
        break;
      }
      if ((I.Leaves == Transfer::Jump ||
           I.Leaves == Transfer::ConditionalJump) &&
          !I.LeavesFunction && I.Target >= Start)
        End = std::min(End, I.Target);
    }
    if (End == InvalidVA || Next > Start || (Subtract && End != Start))
      return false;
    const uint64_t Span = Subtract ? Start - Next : End - Start;
    if (Span < Stride || Span > UINT32_MAX ||
        Span / Stride >= fast::limits::kMaxJumpTableEntries)
      return false;
    for (uint64_t I = 0; I <= Span; I += Stride)
      Bytes.push_back(I);
  }
  llvm::sort(Bytes);
  Bytes.erase(std::unique(Bytes.begin(), Bytes.end()), Bytes.end());
  for (uint64_t I : Bytes) {
    const va_t At = Values.constantBits(Base) + (Subtract ? -I : I);
    if (I > UINT32_MAX || !Image.isCodeRange(At, 1) || Names.functionAt(At)) {
      Jump.Targets.clear();
      return false;
    }
    Jump.Targets.push_back({At, static_cast<uint32_t>(I)});
  }
  Jump.Kind = Closed ? JumpKind::Table : JumpKind::Runtime;
  if (!Closed)
    Jump.Why = "its code offset has no proven upper bound";
  // A loop can carry the computed address back to the jump without
  // carrying the register from which its displacement was formed.
  Jump.Index = Source == Destination
                   ? By
                   : Values.operation(NdOp::INT_SUB, N.Size,
                                      Subtract ? Base : Destination,
                                      Subtract ? Destination : Base);
  return true;
}

// Some EFI kernels place tables in writable boot data. The
// guarded range establishes that the runtime load can be shown, never
// the contents of a slot. Do not publish any successors or call facts.
static bool mappedKernelOffsets(const BinaryImage &Image,
                                const JumpTableShape &Shape, uint64_t Count) {
  const auto *Kernel = Image.AArch64LinuxKernel.get();
  if (!Kernel || Image.Arch != Arch::AArch64 || Image.IsRelocatable ||
      !Image.BytePatchRanges.empty() || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits64 || Shape.Base % 4 ||
      !Image.isCodeRange(Shape.Base, 4))
    return false;
  const auto Start = Shape.Table;
  // AArch64 byte and halfword indices count instructions. A signed
  // word carries a byte offset relative to the case anchor.
  const bool Compact = Shape.Entries == JumpTableShape::Entry::UnsignedOffset &&
                       Shape.Shift == 2 &&
                       (Shape.EntryBytes == 1 || Shape.EntryBytes == 2);
  const bool Relative = Shape.Entries == JumpTableShape::Entry::SignedOffset &&
                        !Shape.Shift && Shape.EntryBytes == 4;
  if ((!Compact && !Relative) || Start % Shape.EntryBytes)
    return false;
  // The caller bounded Count before attempting the first read.
  const auto Bytes = static_cast<uint32_t>(Count * Shape.EntryBytes);
  if (Start > InvalidVA - Bytes ||
      Image.hasUnappliedCodeRelocation(Start, Bytes))
    return false;
  if (Compact)
    return isFileBackedWritableImageRange(Image, Start, Bytes);
  // The loader separately records the anonymous hypervisor data
  // between adjacent linker bounds, even in an executable EFI mapping.
  const auto [Begin, End] = Kernel->UnnamedHypROData;
  if (Start < Begin || Start >= End || Bytes > End - Start)
    return false;
  const auto *Sec = Image.getSectionFor(Start);
  const auto *Seg = Image.getSegmentFor(Start);
  return Sec && Sec->isReadable() && Seg && Seg->isReadable() &&
         isFileBackedCodeImageRange(Image, Start, Bytes);
}

// A runtime jump still needs a complete, readable pointer slot. The
// mapping proves its extent only. Its contents need not name a function.
static const Section *mappedJumpSlot(const BinaryImage &Image, va_t At,
                                     unsigned Width) {
  if (Image.Arch != Arch::X86 || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits32 || Image.IsRelocatable || !Width ||
      At > UINT32_MAX - (Width - 1))
    return nullptr;
  const auto *Section = Image.getSectionFor(At);
  const auto End = Image.mappedObjectOwnerEnd(At);
  if (!Section || !Section->isReadable() || !End || At >= *End ||
      Width > *End - At)
    return nullptr;
  return Section;
}

bool Resolver::throughTable(const Statement &S, Value Destination,
                            uint32_t Block, bool FrameGivenBack,
                            ResolvedJump &Jump) {
  int64_t SlotBase = 0;
  bool SignedAddress = false;
  JumpTableShape Shape;
  const auto Match = [&](Value V) {
    if (!Registers.MatchJumpTable)
      return false;
    if (Registers.SignedPointerBytes &&
        signedPointerTable(V, Block, Shape, SlotBase)) {
      SignedAddress = true;
      return true;
    }
    return Registers.MatchJumpTable(Values, Registers.AddressBytes, V, Shape);
  };
  bool Matched = Match(Destination);
  // A delay slot of the guard's branch may scale the index before the jump's
  // block starts, which then adds the offset alone.
  if (!Matched)
    if (const Value Rescaled = rescaledTable(Destination, Block))
      Matched = Match(Rescaled);
  // Keep the register and spill assumptions of position-independent
  // code. PE64 may instead materialize its image base on each loop edge.
  if (!Matched && Image.Format == BinaryFormat::COFF &&
      Image.Arch == Arch::X64 &&
      Values.isOperation(Destination, NdOp::INT_ADD) &&
      !Values.isConstant(Values.node(Destination).B)) {
    Memo.clear();
    const Value Fixed = pullBack(Destination, NoBlock, NoBlock, 0);
    if (Fixed && Fixed != Destination)
      Matched = Match(Fixed);
  }
  if (Matched) {
    uint64_t First = 0;
    bool Unchecked = false;
    const auto FindBound = [&](Value Index) {
      auto Bound = boundOf(Index, Block, Unchecked);
      if (!Bound && Image.Arch == Arch::X64) {
        Bound = guardedRange(Index, Block, First);
        Unchecked &= !Bound;
      }
      return Bound;
    };
    Value Selector = Shape.Index;
    llvm::SmallVector<uint32_t, 8> Cases;
    const bool ByteCases = signedByteCases(Selector, Block, Cases);
    std::optional<uint64_t> Bound;
    if (ByteCases) {
      if (Cases.empty()) {
        Jump.OpenTarget = true;
        Jump.Why = "its guards do not prove a nonempty set of forward slots";
        return true;
      }
      First = Cases.front();
      Bound = Cases.back();
    } else {
      Bound = FindBound(Selector);
    }
    // For a table of indices the guard can constrain the value selecting
    // a byte or word. Keep both the ranges and case labels in that domain.
    IndexTable Indices;
    if (!Bound &&
        matchIndexTable(Values, Registers.AddressBytes, Shape.Index, Indices)) {
      Selector = Indices.Index;
      Bound = FindBound(Selector);
    }
    if (!Bound && Image.Format == BinaryFormat::COFF &&
        Image.Arch == Arch::X64) {
      if (earlierCases(Selector, Block, Cases)) {
        First = Cases.front();
        Bound = Cases.back();
      } else {
        Cases.clear();
        if (FrameGivenBack && Shape.Entries == JumpTableShape::Entry::Address &&
            mutableRecord(Shape.Index, Block, Shape.Table)) {
          Jump.Kind = JumpKind::Runtime;
          Jump.Why = "a writable record supplies its target at runtime";
          Jump.Describe = true;
          return true;
        }
      }
    }
    // Partial coverage is useful only where a guard actually bounds a
    // path into this table. Read precisely the union of those intervals;
    // the original computed destination remains explicit on all others.
    llvm::SmallVector<std::pair<uint64_t, uint64_t>, 4> Intervals;
    const auto &G = Graph.Blocks[Block];
    if (!Bound && Image.Format == BinaryFormat::COFF &&
        Image.Arch == Arch::X64 && G.PredCount > 1 &&
        G.PredCount <= fast::limits::kMaxGuardChain) {
      for (uint32_t Pred : Graph.preds(G)) {
        uint64_t Begin = 0;
        if (const auto End = guardedRange(Selector, Block, Begin, Pred)) {
          Intervals.emplace_back(Begin, *End);
          Bound = std::max(Bound.value_or(0), *End);
        }
      }
    }
    // Where nothing checks the index, what lies behind the table shows where
    // it ends: a mask lets through more than the table has, and so do the
    // values the index is given where the compiler knew some not to come.
    const bool OfTheTable =
        Cases.empty() && Intervals.empty() && Indices.Index == NoValue;
    std::optional<OpenTable> Open;
    if (ReadsOpenTables && Unchecked && OfTheTable) {
      Open = readOpenTable(Shape, Bound);
      if (Open)
        Bound = Open->Entries - 1;
    }
    // An interpreter that has a function for each of its operations leaves
    // for the next one through a table of them.
    if (FrameGivenBack && OfTheTable && !Open &&
        Shape.Entries == JumpTableShape::Entry::Address &&
        (!mayLeadBack() ||
         holdsFunctions(Shape, First, Bound, Bound && !Unchecked))) {
      Jump.Kind = JumpKind::Tail;
      return true;
    }
    if (!Bound) {
      Jump.OpenTarget = true;
      Jump.Why = "no guard bounds the index of its jump table";
      return true;
    }
    if (*Bound >= fast::limits::kMaxJumpTableEntries) {
      Jump.Why = "its jump table would have more than " +
                 std::to_string(fast::limits::kMaxJumpTableEntries) +
                 " entries";
      return true;
    }
    const uint64_t Count = Cases.empty() ? *Bound - First + 1 : Cases.size();
    std::vector<va_t> Cartridge;
    if (Image.ARMGameBoyAdvance &&
        (Shape.Entries == JumpTableShape::Entry::Address ||
         Shape.Entries == JumpTableShape::Entry::Place)) {
      // The lifted bound alone cannot rule out another entrance at
      // the predicated PC write. Check both the code and the full table.
      if (OfTheTable && !First && !Unchecked &&
          Shape.EntryBytes == sizeof(uint32_t))
        Cartridge =
            armCartridgeTargets(Image, S.Address, Shape.Table, Count,
                                Shape.Entries == JumpTableShape::Entry::Place);
      if (Cartridge.empty()) {
        Jump.OpenTarget = true;
        Jump.Why = "its cartridge jump table or guard is not proved";
        return true;
      }
    }
    if (SignedAddress) {
      // Sign extension of the slot address must be linear across all cases.
      const auto Last = static_cast<int64_t>(*Bound * Shape.EntryBytes);
      // Sparse cases can start after zero and leave gaps. The address
      // proof still covers every byte up to the last possible slot.
      const uint64_t Size = (*Bound + 1) * Shape.EntryBytes;
      if ((!ByteCases && (!OfTheTable || First)) ||
          !llvm::isInt<32>(SlotBase + Last) ||
          !llvm::isInt<32>(llvm::SignExtend64<32>(Shape.Table) + Last) ||
          Shape.Table + Size > (uint64_t{1} << 32) || Image.IsRelocatable ||
          !Image.readOnlyAfterRelocations(Shape.Table, Size) ||
          Image.functionHasBytePatch(FunctionEntry) ||
          Image.hasBytePatchIn(Shape.Table, Size)) {
        Jump.Why = "its jump table has no fixed range of slots";
        return true;
      }
    }
    const va_t CaseEnd =
        ByteCases ? Image.getFunctionMetadataEnd(FunctionEntry, Names.Owners)
                  : InvalidVA;
    // A mapped but unproved slot can still supply the original
    // runtime destination. Never carry a partial case list across a
    // failed read. For a PE32 table in code require independent work or a
    // verified reference to its base from the dispatch instruction.
    const auto CanKeepRuntimeSlot = [&](va_t At, unsigned Width) {
      if (S.A == NoValue)
        return false;
      if (At == Shape.Table && !First && Cases.empty() &&
          Indices.Index == NoValue && mappedKernelOffsets(Image, Shape, Count))
        return true;
      const auto *Section = mappedJumpSlot(Image, At, Width);
      const fast::Block &B = Graph.Blocks[Block];
      const auto &Last = Function.Instructions[B.First + B.Count - 1];
      return Section &&
             ((!Section->isExecutable() && !Image.isCodeRange(At, 1)) ||
              Body.hasIndependentEffect(Values, true) ||
              (Last.Address == S.Address &&
               hasRelocatedX86TableBase(Image, Last, Shape)));
    };
    // An interpreter jumps by a field of the instruction it read and checks
    // nothing: the field can hold more values than the table has entries.
    // Each entry is the address of a case for good, so the table ends before
    // the first slot that holds something else: no address of code, or,
    // after cases that are not, the entry of a function.
    bool MayEnd = !Open && Unchecked && OfTheTable &&
                  Shape.Entries == JumpTableShape::Entry::Address;
    bool Ends = Open && Open->Ends;
    llvm::SmallVector<uint32_t, 2> Unused;
    const auto TableEnds = [&](uint64_t J) {
      if (!MayEnd ||
          Jump.Targets.size() < fast::limits::kMinUnguardedTableEntries ||
          Jump.Targets.size() + Unused.size() != J)
        return false;
      return Ends = true;
    };
    const bool Unguarded = MayEnd || Open;
    bool ReadBefore =
        OfTheTable && LastTable.readBy(Shape, First, Count, Unguarded);
    if (ReadBefore) {
      Jump.Targets = LastTable.Cases.Targets;
      Jump.Describe = LastTable.Cases.Describe;
      Jump.Why = LastTable.Cases.Why;
    } else {
      Jump.Targets.reserve(Count);
    }
    bool LeftOut = false;
    for (uint64_t J = ReadBefore ? Count : 0; J < Count; ++J) {
      const uint64_t I = Cases.empty() ? First + J : Cases[J];
      if (!Intervals.empty() &&
          llvm::none_of(Intervals, [I](const auto &Range) {
            return Range.first <= I && I <= Range.second;
          }))
        continue;
      uint64_t Entry = I;
      if (Indices.Index != NoValue) {
        const va_t From = Indices.Table + I * Indices.EntryBytes;
        const std::optional<uint64_t> Picked =
            offsetEntry(From, Indices.EntryBytes);
        if (!Picked) {
          Jump.Targets.clear();
          Jump.OpenTarget = CanKeepRuntimeSlot(From, Indices.EntryBytes);
          if (Jump.OpenTarget) {
            Jump.Why =
                "unverified jump table index at 0x" + llvm::utohexstr(From);
            return true;
          }
          Jump.Why = "an entry of the indices into its jump table at 0x" +
                     llvm::utohexstr(From) +
                     " is not in memory that is read-only once loaded";
          return true;
        }
        Entry = *Picked;
      }
      const va_t At = Shape.Table + Entry * Shape.EntryBytes;
      bool Settled = false;
      const std::optional<uint64_t> Target =
          Cartridge.empty() ? destinationOf(Shape, At, Settled)
                            : std::optional<uint64_t>(Cartridge[J]);
      const JumpCase Case =
          caseAt(Target.value_or(0), static_cast<uint32_t>(I));
      if (Target && CaseEnd != InvalidVA &&
          (Case.Target < FunctionEntry || Case.Target >= CaseEnd)) {
        Jump.Targets.clear();
        Jump.OpenTarget = true;
        Jump.Why = "a byte index reaches code outside the function";
        return true;
      }
      // An address the loader leaves in the slot of an ELF image has to be
      // one of code.
      if (Settled && !Image.isCodeRange(Case.Target, 1)) {
        if (TableEnds(J))
          break;
        Jump.Targets.clear();
        Jump.Why = "the entry of its jump table at 0x" + llvm::utohexstr(At) +
                   " is no address of code";
        return true;
      }
      if (Target && openTables().codeEnd() == Case.Target) {
        Unused.push_back(static_cast<uint32_t>(I));
        continue;
      }
      if (MayEnd && Target && Names.functionAt(Case.Target)) {
        if (TableEnds(J))
          break;
        // A table of functions, not of cases.
        MayEnd = false;
      }
      if (!Target) {
        if (TableEnds(J))
          break;
        Jump.Targets.clear();
        Jump.OpenTarget = CanKeepRuntimeSlot(At, Shape.EntryBytes);
        if (Jump.OpenTarget) {
          Jump.Why = "unverified jump table entry at 0x" + llvm::utohexstr(At);
          return true;
        }
        Jump.Why = "an entry of its jump table at 0x" + llvm::utohexstr(At) +
                   " is not in memory that is read-only once loaded";
        return true;
      }

      if (!Image.isCodeRange(Case.Target, 1) && excluded(Selector, I, Block)) {
        LeftOut = true;
        continue;
      }
      Jump.Targets.push_back(Case);
    }
    if (!ReadBefore && !Jump.Targets.empty()) {
      const uint32_t Last = Jump.Targets.back().Index;
      while (Ends && !Unused.empty() && Unused.back() > Last)
        Unused.pop_back();
      Jump.Why = describeTable(
          Ends ? std::optional<uint64_t>(Last) : std::nullopt, Unused);
      Jump.Describe = !Jump.Why.empty();
    }
    if (OfTheTable && !ReadBefore && !LeftOut)
      LastTable = {Shape, First, Count, Unguarded, Jump};
    if (Jump.Targets.empty()) {
      Jump.Why = "no reachable entry of its jump table";
      return true;
    }
    Jump.Index = Selector;
    Jump.IntoCode = Shape.Entries == JumpTableShape::Entry::Place;
    Jump.OpenTable = Open.has_value();
    if (Intervals.empty()) {
      Jump.Kind = JumpKind::Table;
    } else {
      Jump.Kind = JumpKind::Runtime;
      Jump.Why = "only some paths bound the index of its jump table";
    }
    return true;
  }
  return false;
}

bool Resolver::throughTablesBefore(const Statement &S, Value Destination,
                                   ResolvedJump &Jump) {
  const ValueNode Carried = Values.node(Destination);
  if (Carried.Kind != ValueKind::Entry || Carried.B != S.Block)
    return false;
  // The blocks whose start is asked about, each with the register that
  // carries the address there.
  llvm::SmallVector<std::pair<uint32_t, uint32_t>, 8> Work{
      {S.Block, Carried.A}};
  std::vector<JumpCase> Targets;
  ResolvedJump Last;
  std::string Ends;
  unsigned Steps = 0;
  for (size_t I = 0; I < Work.size(); ++I) {
    const auto [At, Cell] = Work[I];
    const Block &G = Graph.Blocks[At];
    if (At == Graph.Entry || G.ExceptionEntry || !G.PredCount)
      return false;
    for (uint32_t Pred : Graph.preds(G)) {
      if (++Steps > fast::limits::kMaxCaseProofSteps ||
          !Body.Blocks[Pred].Evaluated)
        return false;
      const Value Before = atEnd(Pred, Cell);
      const ValueNode N = Values.node(Before);
      if (N.Kind == ValueKind::Entry && N.B == Pred) {
        if (const std::pair<uint32_t, uint32_t> From{Pred, N.A};
            !llvm::is_contained(Work, From))
          Work.push_back(From);
        continue;
      }
      // An address of code the way itself names is one destination.
      if (N.Kind == ValueKind::Constant && N.Aux == ValueGraph::IsAddress) {
        const JumpCase To = caseAt(Values.constantBits(Before), 0);
        if (!Image.isCodeRange(To.Target, 1) || Names.functionAt(To.Target))
          return false;
        Targets.push_back(To);
        continue;
      }
      ResolvedJump Way;
      Way.Statement = Jump.Statement;
      if (!throughTable(S, Before, Pred, /*FrameGivenBack=*/false, Way) ||
          Way.Kind != JumpKind::Table)
        return false;
      if (Way.Targets == Last.Targets)
        continue;
      Targets.insert(Targets.end(), Way.Targets.begin(), Way.Targets.end());
      Jump.IntoCode |= Way.IntoCode;
      Last = std::move(Way);
      if (Last.Describe)
        Ends = Last.Why;
    }
  }
  if (Targets.empty())
    return false;
  // Each destination is told by its own address, of which the low word is
  // enough: the code of a function lies closer together than that.
  for (JumpCase &To : Targets) {
    if (To.Target >> 32 != Targets.front().Target >> 32)
      return false;
    To.Index = static_cast<uint32_t>(To.Target);
  }
  llvm::sort(Targets, [](const JumpCase &A, const JumpCase &B) {
    return A.Target < B.Target;
  });
  Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
  Jump.Index = Destination;
  if (Registers.JumpClears)
    Jump.Index = Values.operation(
        NdOp::INT_AND, Carried.Size, Destination,
        Values.constant(~uint64_t(Registers.JumpClears), Carried.Size));
  if (Targets.front().Target >> 32)
    Jump.Index = Values.bytes(Jump.Index, 0, 4);
  Jump.Targets = std::move(Targets);
  Jump.Kind = JumpKind::Table;
  Jump.Describe = !Ends.empty();
  Jump.Why = std::move(Ends);
  return true;
}

void Resolver::resolve(uint32_t Index, ResolvedJump &Jump) {
  const Statement &S = Body.Statements[Index];
  Jump.Statement = Index;
  // A direct transfer with symbolic cleanup is already classified. It
  // has no computed operand to resolve and no proven call contract.
  if (S.Jump == JumpKind::Runtime) {
    Jump.Kind = JumpKind::Runtime;
    return;
  }
  Jump.Kind = JumpKind::Unresolved;
  FromCallClobber = false;
  ProofSteps = 0;
  // The evaluator already treats a known function entry as a tail call.
  // An image address inside code instead continues the current walk, with
  // the current frame and registers, just like a direct branch.
  const auto ContinueAt = [&](va_t Target) {
    Jump.Kind = JumpKind::Table;
    Jump.Targets.push_back(caseAt(Target, 0));
  };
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
      Jump.OpenTarget = true;
      Jump.Why = "it jumps through a slot with its frame still in place";
      return;
    }
    // A PE dispatch slot belongs to the runtime. The image's initial
    // pointer is not necessarily the callee when the jump executes.
    const bool Dispatcher =
        Image.Format == BinaryFormat::COFF && Image.Arch == Arch::X64 &&
        (Image.hasRuntimeCallablePointerSlotAt(
             S.Target, RuntimeCallablePointerSlotKind::GuardCFDispatch) ||
         Image.hasRuntimeCallablePointerSlotAt(
             S.Target, RuntimeCallablePointerSlotKind::GuardXFGDispatch));
    if (Dispatcher) {
      Jump.Kind = JumpKind::Runtime;
      Jump.Why = "the runtime supplies the dispatch target";
      return;
    }
    if (!Names.importAt(S.Target) &&
        Image.readOnlyAfterRelocations(S.Target, Registers.AddressBytes)) {
      const std::optional<va_t> Fixed = functionHeldAt(S.Target);
      if (!Fixed || *Fixed == FunctionEntry) {
        // Preserve the indirection as written. An unknown data slot is
        // neither a local case nor evidence of a tail-call convention.
        if (const Section *Slot =
                mappedJumpSlot(Image, S.Target, Registers.AddressBytes))
          Jump.OpenTarget =
              !Slot->isExecutable() && !Image.isCodeRange(S.Target, 1);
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
  if (Values.isConstant(Destination)) {
    const auto &Node = Values.node(Destination);
    const auto At = Values.constantBits(Destination);
    // SPU indirect transfers consume a masked offset in a fixed local
    // store. The offset may come from integer arithmetic, including
    // ILA. Follow only a complete instruction in executable storage.
    const bool Code =
        Image.Arch == Arch::SPU
            ? Node.Size == spu::kWordBytes &&
                  Node.Aux != ValueGraph::NegatedAddress &&
                  spu::mappedInstruction(Image, At)
            : Node.Aux == ValueGraph::IsAddress && Image.isCodeRange(At, 1);
    if (Code) {
      ContinueAt(At);
      return;
    }
  }
  if (throughTable(S, Destination, S.Block, FrameGivenBack, Jump)) {
    if (Jump.Kind == JumpKind::Table)
      Selectors.emplace_back(S.Block, Jump.Index);
    return;
  }
  if (throughTablesBefore(S, Destination, Jump))
    return;
  if (Image.Arch == Arch::X64 && codeOffsets(Destination, Jump))
    return;
  const bool Win64 =
      Image.Format == BinaryFormat::COFF && Image.Arch == Arch::X64;
  const auto Target = Values.node(Destination);
  if (Win64 && Target.Size == Registers.AddressBytes) {
    // After a constant selector folds away, an image-relative entry
    // still denotes a single destination if the slot is immutable.
    if (Values.isOperation(Destination, NdOp::INT_ADD) &&
        Values.asConstant(Target.B) == Image.Base &&
        Values.isOperation(Target.A, NdOp::INT_ZEXT)) {
      const ValueNode Slot = Values.node(Values.node(Target.A).A);
      if (Slot.Kind == ValueKind::Load && Slot.Size == 4 && !Slot.Aux &&
          Values.isConstant(Slot.A))
        if (const auto Offset =
                offsetEntry(Values.constantBits(Slot.A), Slot.Size)) {
          const va_t To = Image.Base + *Offset;
          if (To >= Image.Base && Image.isCodeRange(To, 1) &&
              !Names.functionAt(To)) {
            ContinueAt(To);
            return;
          }
        }
    }
    // Resuming with a replacement stack and a PC loaded from memory
    // transfers machine state, not arguments to another function.
    if (StackPointer != NoValue &&
        (Values.node(StackPointer).Kind == ValueKind::Load ||
         Values.node(StackPointer).Kind == ValueKind::Operation) &&
        Target.Kind == ValueKind::Load && !Target.Aux &&
        !Values.isConstant(Target.A) && !scalesIndex(Target.A, 0)) {
      Jump.Kind = JumpKind::Runtime;
      Jump.Why = "its continuation and stack are supplied at runtime";
      return;
    }
    // A store into the destination itself precludes reading the target
    // from the original image. Keep both the store and the transfer.
    const auto Statements = Body.statements(Body.Blocks[S.Block]);
    if (FrameGivenBack && Target.Kind == ValueKind::Operation &&
        Statements.size() >= 2) {
      const auto &Before = Statements[Statements.size() - 2];
      if (Before.Kind == StatementKind::Store && !Before.Space &&
          Before.A == Destination) {
        Jump.Kind = JumpKind::Runtime;
        Jump.Why = "it writes the destination before jumping there";
        return;
      }
    }
  }
  if (Win64 && returnRelative(Destination, StackPointer)) {
    Jump.Kind = JumpKind::Runtime;
    Jump.Why = "the caller supplies the base of the continuation table";
    Jump.Describe = true;
    return;
  }
  if (!FrameGivenBack) {
    Jump.Why = "it is not a jump table this route reads and its frame is "
               "still in place";
    Jump.Unmatched = true;
    Jump.OpenTarget = !Values.isConstant(Destination);
    return;
  }
  if (!isCalleePointer(Destination, S.Block)) {
    if (!Values.stackAfter(StackPointer) && sortedCallbacks(S, Destination)) {
      Jump.Kind = JumpKind::Tail;
      return;
    }
    if (Win64 && Target.Size == Registers.AddressBytes) {
      // A register can survive a series of joins. Resolve a single
      // reaching load without enumerating the paths through those joins.
      const Value Origin = definition(Destination);
      const auto Source = Values.node(Origin);
      if (Origin != Destination && Source.Kind == ValueKind::Load &&
          Source.Size == Registers.AddressBytes && !Source.Aux &&
          !Values.isConstant(Source.A) && !scalesIndex(Source.A, 0)) {
        Jump.Kind = JumpKind::Tail;
        return;
      }
      if (packedPointer(Origin)) {
        Jump.Kind = JumpKind::Runtime;
        Jump.Why = "a vector load supplies the destination at runtime";
        Jump.Describe = true;
        return;
      }
    }
    // An index can select an object whose pointer then supplies a fixed
    // dispatch slot. Retain both loads. There is no proof of a signature
    // or a closed set of targets. A scaled final slot still needs a guard.
    if (Win64 && Target.Kind == ValueKind::Load && !Target.Aux &&
        Target.Size == Registers.AddressBytes) {
      Value Base = Target.A;
      if (Values.isOperation(Base, NdOp::INT_ADD) &&
          Values.isConstant(Values.node(Base).B))
        Base = Values.node(Base).A;
      const ValueNode Pointer = Values.node(Base);
      if (Pointer.Kind == ValueKind::Load && !Pointer.Aux &&
          Pointer.Size == Registers.AddressBytes) {
        Jump.Kind = JumpKind::Runtime;
        Jump.Why = "a loaded pointer supplies its dispatch slot at runtime";
        return;
      }
    }
    // A dispatcher may forward an incoming register through many paths.
    // This proves the transfer expression but no callee signature.
    if (Win64 && Target.Kind == ValueKind::Entry) {
      const auto Source = Values.node(definition(Destination));
      if (Source.Kind == ValueKind::Entry && Source.B == Graph.Entry) {
        Jump.Kind = JumpKind::Runtime;
        Jump.Why = "it forwards the incoming register at runtime";
        return;
      }
    }
    Jump.OpenTarget = !Values.isConstant(Destination);
    Jump.Why = "its destination is not known to be another function";
    return;
  }
  if (FromCallClobber) {
    Jump.Kind = Win64 ? JumpKind::Runtime : JumpKind::Unresolved;
    Jump.OpenTarget = !Win64;
    Jump.Why = "its destination depends on a register left by a call";
    Jump.LeftByCall = true;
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
  // Twice a value is also the value added to itself.
  if (Scaled.Opcode == NdOp::INT_ADD && Scaled.A == Scaled.B && Scale == 2) {
    Index = Scaled.A;
    return true;
  }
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
    const FunctionBody &Body, ValueGraph &Values,
    const ExploredFunction &Function, std::vector<ResolvedJump> &Jumps,
    const CallFacts *Facts, bool ReadsOpenTables) {
  Jumps.clear();
  Resolver R(Image, Registers, Names, Graph, Body, Values, Function, Facts,
             ReadsOpenTables);
  for (uint32_t I = 0; I < Body.Statements.size(); ++I)
    if (Body.Statements[I].Kind == StatementKind::ComputedJump) {
      Jumps.emplace_back();
      R.resolve(I, Jumps.back());
      Jumps.back().AsksResults = R.takeAskedResults();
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
    const ValueNode N = Values.node(Next);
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
      if (B.Dominator == NoBlock || B.PredCount == 0)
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
