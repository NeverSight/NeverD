//===- FastValue.h - Values of the fast route -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The values one function computes, as a graph of immutable nodes. A node
/// is a constant, the value a register holds where a block starts, the result
/// of a memory read or of a call, or a LowIR operation applied to other
/// nodes. Equal pure nodes are one node. The graph defines no operation of
/// its own: an operation keeps its LowIR opcode, constants fold through the
/// shared scalar evaluator, and the rewrites applied here are identities of
/// fixed-width integers.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTVALUE_H
#define NEVERD_LIB_FAST_FASTVALUE_H

#include "FastElements.h"

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"

#include "llvm/ADT/ArrayRef.h"

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::fast {

/// A node of the value graph, by index. Zero names no value.
using Value = uint32_t;
inline constexpr Value NoValue = 0;

enum class ValueKind : uint8_t {
  /// No node.
  None,
  /// An integer: A and B hold its low and high 32 bits. Aux says whether
  /// it is an address of the image, as ValueGraph::NotAddress and the
  /// values after it.
  Constant,
  /// The stack pointer where the function starts, plus the signed 64-bit
  /// constant in A and B. C is zero, or names a call of the function whose
  /// effect on the stack pointer is not known: the address then lies
  /// further up by what that call, and the calls before it that C's own
  /// record names, took off the stack, which the constant counts as
  /// nothing.
  Stack,
  /// What register cell A holds where block B starts.
  Entry,
  /// Size bytes read at address A. B orders the read among the function's
  /// stores and calls: reads of one address under one B see one value. Aux
  /// is the NdMemoryAddressSpace.
  Load,
  /// The result of statement A. B numbers it: a call's are its integer
  /// result, that result's second half and its floating one, in this order;
  /// any other statement's are the first, and after ValueGraph::OtherResults
  /// the others, each by the register cell the instruction leaves it in.
  Result,
  /// What register cell B holds after A when a call leaves it
  /// undefined or a listing could not lift the instruction that wrote it.
  Clobbered,
  /// LowIR operation Opcode applied to A, B and C, in the order of its
  /// inputs. Opcode INTRINSIC is an operation the architecture names, Aux
  /// its name (ValueGraph::named).
  Operation,
  /// A with the bytes from byte offset C on replaced by B. Aux says whether
  /// A's other bytes are any part of the value, as ValueGraph::Whole and
  /// LowOnly.
  Piece,
};

struct ValueNode {
  ValueKind Kind = ValueKind::None;
  NdOp Opcode = NdOp::NOP;
  /// Bytes of the value.
  uint8_t Size = 0;
  uint8_t Aux = 0;
  uint32_t A = 0;
  uint32_t B = 0;
  uint32_t C = 0;
};

/// The nodes of one function. Cleared between functions, keeping its memory.
class ValueGraph {
public:
  ValueGraph();

  /// Empties the graph. \p Expected is about how many nodes will follow:
  /// the index starts large enough for them.
  void clear(size_t Expected = 0);

  /// Readers need only the nodes. The next insertion or lookup by content
  /// rebuilds the table without changing any value numbers.
  void releaseValueIndex() { std::vector<Value>().swap(Index); }

  /// Gives \p Visit each array of what the graph holds. The index is not
  /// among them: once these are replaced, forgetValueIndex() has the next
  /// insertion rebuild it.
  template <typename Fn> void eachArray(Fn Visit) {
    Visit(Nodes);
    Visit(Watched);
    Visit(LowEntryReads);
    Visit(LowArithmetic);
    Visit(Loads);
    Visit(Pieces);
    Visit(NamedLanes);
    Visit(OnlyCounted);
  }
  void forgetValueIndex() {
    Index.clear();
    IndexEntries = false;
  }
  /// Says of \p Numbers, constants of a function that has been read, that they
  /// are addresses: so is then what was made with each of them.
  void tellAddresses(llvm::ArrayRef<Value> Numbers) {
    for (const Value V : Numbers)
      Nodes[V].Aux = IsAddress;
    if (!Numbers.empty())
      forgetValueIndex();
  }

  /// How a call's second integer result and its floating one are numbered,
  /// and where the numbers of an instruction's results after the first
  /// start: none of them is one of a call's.
  enum : uint32_t { SecondResult = 1, FloatResult = 2, OtherResults = 3 };

  /// What a constant is to the image: a number, an address, or an address
  /// negated, which a sum with an address turns back into a number.
  enum : uint8_t { NotAddress = 0, IsAddress = 1, NegatedAddress = 2 };

  const ValueNode &node(Value V) const { return Nodes[V]; }
  /// Every node by its value, for a scan of many.
  llvm::ArrayRef<ValueNode> nodes() const { return Nodes; }
  size_t size() const { return Nodes.size(); }
  /// Where the image's functions lie, from \p First to \p Last: the
  /// constants made inside it are kept apart, in the order they were made.
  void watch(uint64_t First, uint64_t Last) {
    WatchFirst = First;
    WatchSize = Last - First + 1;
  }
  llvm::ArrayRef<Value> watched() const { return Watched; }
  /// What blocks were entered with in a cell, each once for every width
  /// its low bytes were first read at: a cell no such value names is read
  /// whole wherever it is read.
  llvm::ArrayRef<Value> lowEntryReads() const { return LowEntryReads; }
  /// The arithmetic wider than an int something took the low bytes of, each
  /// once for every width they were first taken at: those come of as many low
  /// bytes of what it is made of.
  llvm::ArrayRef<Value> lowArithmetic() const { return LowArithmetic; }
  /// Whether the low bytes of what \p Opcode makes come of the low bytes of
  /// its operands alone, as those of a sum do. A shift's count is read whole.
  static bool lowOfLow(NdOp Opcode) {
    switch (Opcode) {
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_MULT:
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
    case NdOp::INT_LEFT:
    case NdOp::INT_NOT:
    case NdOp::INT_NEGATE:
    case NdOp::INT_NEG2:
      return true;
    default:
      return false;
    }
  }
  /// The reads of memory, in the order they were made.
  llvm::ArrayRef<Value> loads() const { return Loads; }

  Value constant(uint64_t Bits, unsigned Size, uint8_t Provenance = 0);
  /// The value the program counter, or the register a call leaves its
  /// return address in, holds while an instruction runs: a constant, but
  /// no address the function keeps, so it is not among the watched ones
  /// until something else makes the same constant.
  Value counter(uint64_t Bits, unsigned Size, uint8_t Provenance = 0);
  Value stack(int64_t Offset, unsigned Size, uint32_t After = 0);
  /// The evaluator requests an incoming cell only on its first read.
  /// Other clients use entry(), which can revisit any block.
  Value entryOnFirstCellRead(uint32_t Cell, uint32_t Block, unsigned Size);
  Value entry(uint32_t Cell, uint32_t Block, unsigned Size);
  Value load(Value Address, uint32_t Order, unsigned Size, uint8_t Space);
  Value result(uint32_t Statement, uint32_t Number, unsigned Size);
  Value clobbered(uint32_t Statement, uint32_t Cell, unsigned Size);

  /// \p Opcode applied to the operands, simplified. NoValue operands are
  /// absent inputs.
  Value operation(NdOp Opcode, unsigned Size, Value A, Value B = NoValue,
                  Value C = NoValue) {
    if (Opcode == NdOp::COPY && A != NoValue && Nodes[A].Size == Size)
      return A;
    return simplify(Opcode, Size, A, B, C);
  }

  /// The low \p Size bytes of \p V from byte \p Offset on.
  Value bytes(Value V, unsigned Offset, unsigned Size);
  /// \p V widened with zeros to \p Size bytes.
  Value zeroExtended(Value V, unsigned Size);
  /// Whether the bytes a write of a register's low ones left there are part
  /// of the value: they are where the code put them there for that write to
  /// complete, and are not where the register merely still held them, as
  /// where `mov dl, 1` passes a truth value.
  enum : uint8_t { Whole = 0, LowOnly = 1 };
  /// \p Old with \p New's bytes written from byte \p Offset on.
  Value piece(Value Old, Value New, unsigned Offset, uint8_t Rest = Whole);
  /// Whether \p V is \p Old with its low bytes replaced by \p New: a piece
  /// of it, or the read-modify-write x86's setcc lifts to,
  /// `old & ~mask | zext(new)`, whose mask clears exactly those bytes.
  bool lowBytesWritten(Value V, Value &Old, Value &New) const;
  /// Every piece, in the order they were made.
  llvm::ArrayRef<Value> pieces() const { return Pieces; }
  /// The low bytes that are all of the value a register holds, where a
  /// write of only those made it, or a copy of such a register: the value
  /// written, or NoValue where the whole register is the value.
  Value lowOnly(Value V) const;
  /// What the last write of the low bytes of a register put there, where
  /// \p V is that register, widened or cut, and that write covers the low
  /// \p Bytes bytes; NoValue otherwise.
  Value lowWritten(Value V, unsigned Bytes) const;
  /// Whether the low \p Bytes of \p V are computed from such a part, through
  /// at most \p Depth sums, products, shifts and widenings, none of which
  /// carries anything down from above them.
  bool readsLowWritten(Value V, unsigned Bytes, unsigned Depth) const;
  /// The value whose low bytes are \p Low and whose remaining bytes are
  /// \p High, \p Size bytes together.
  Value joined(Value High, Value Low);
  /// \p Lanes, the numbers a vector instruction makes side by side, as the
  /// one operation \p Name of the architecture's (RegisterModel::NameOf) on
  /// \p A, \p B and \p C. The bytes of one lane stay what makes that lane,
  /// so that code that reads a single number of a vector reads the scalar
  /// operation; those of several are a part of the whole.
  Value named(uint8_t Name, Value Lanes, Value A, Value B = NoValue,
              Value C = NoValue);
  /// Whether \p V is an operation the architecture names.
  bool isNamedOperation(Value V) const {
    return isOperation(V, NdOp::INTRINSIC);
  }
  /// Whether its lanes were given with it (lanesOf()), as those of an
  /// operation on elements are not.
  bool hasLanes(Value V) const {
    return isNamedOperation(V) && !(Nodes[V].Aux & ElementNames);
  }
  /// What the lanes of the named operation \p V are.
  Value lanesOf(Value V) const;
  /// The operation \p Code (elementCode()) on every element of \p A, \p B
  /// and \p C, \p Size bytes together. The bytes of one element are the
  /// operation on that one, so that code that reads a single number of a
  /// vector reads a scalar operation; those of several are a part of the
  /// whole.
  Value elements(uint8_t Code, unsigned Size, Value A, Value B = NoValue,
                 Value C = NoValue);
  /// What such an operation \p V does, or zero where it is none.
  uint8_t elementsOf(Value V) const {
    const ValueNode &N = Nodes[V];
    return N.Kind == ValueKind::Operation && N.Opcode == NdOp::INTRINSIC &&
                   (N.Aux & ElementNames)
               ? N.Aux & ~ElementNames
               : 0;
  }
  /// The numbers an architecture gives the operations it names are below
  /// this one, and the names of those on elements above it.
  enum : uint8_t { ElementNames = 0x80 };
  /// Has what repeats one number or one vector all over a register as the
  /// one operation that is (ElementOperation::Repeated), for a machine whose
  /// operations on elements have names.
  void nameElements() { NamesRepeated = true; }
  /// What \p V repeats so, or NoValue.
  Value repeatedIn(Value V) const;
  /// The block the function starts with, where none leads to it: what it was
  /// entered with is what the function was.
  void setEntryBlock(uint32_t Block) { EntryBlock = Block; }

  bool isConstant(Value V) const {
    return Nodes[V].Kind == ValueKind::Constant;
  }
  /// Whether \p V is a number, or numbers side by side.
  bool isNumbers(Value V) const;
  /// Whether \p V is zero, also one wider than what constants are folded at:
  /// zero widened, and moved up.
  bool isWideZero(Value V) const;
  /// The bits of a constant of at most eight bytes.
  uint64_t constantBits(Value V) const {
    return uint64_t(Nodes[V].A) | (uint64_t(Nodes[V].B) << 32);
  }
  std::optional<uint64_t> asConstant(Value V) const {
    if (!isConstant(V) || Nodes[V].Size > 8)
      return std::nullopt;
    return constantBits(V);
  }
  /// The address register width and, on an ABI such as MIPS n32, the
  /// width of the pointer it carries widened with its sign.
  void setAddressBytes(unsigned Bytes, unsigned SignedBytes) {
    AddressBytes = Bytes;
    SignedPointerBytes = SignedBytes;
  }
  /// Whether the machine keeps the low byte of a value first in memory.
  void setLittleEndian(bool Little) { LittleEndian = Little; }
  /// Where the stack lies in a window of the address space that pointers
  /// narrower than an address reach, \p Bytes wide from \p Base, as the
  /// AVR's data space at 0x800000 does (RegisterModel::StackWindowBase);
  /// none where \p Bytes is zero.
  void setStackWindow(uint64_t Base, unsigned Bytes) {
    StackWindowBase = Base;
    StackWindowBytes = Bytes;
  }

  /// A constant of at most eight bytes read as a signed number of its own
  /// width.
  int64_t signedConstant(Value V) const {
    const unsigned Shift = 64 - Nodes[V].Size * 8;
    return static_cast<int64_t>(constantBits(V) << Shift) >> Shift;
  }
  /// The evaluator can compare addresses relative to the same call. Only
  /// a fixed offset from entry can name a frame slot elsewhere.
  bool isStackRelative(Value V) const {
    return Nodes[V].Kind == ValueKind::Stack;
  }
  bool isStack(Value V) const { return isStackRelative(V) && !stackAfter(V); }
  int64_t stackOffset(Value V) const {
    return static_cast<int64_t>(constantBits(V));
  }
  /// The call of unknown effect on the stack pointer that the stack
  /// address \p V was made after, or zero.
  uint32_t stackAfter(Value V) const { return Nodes[V].C; }
  /// Whether \p V is zero or one by what makes it.
  bool isTruth(Value V) const;
  bool isOperation(Value V, NdOp Opcode) const {
    return Nodes[V].Kind == ValueKind::Operation && Nodes[V].Opcode == Opcode;
  }
  /// How many of the lowest bits of \p V are known to be zero wherever the
  /// image is loaded, looking \p Depth operations deep: all of a number's
  /// below its lowest one, those of an address of the image below the
  /// alignment the image is loaded at, and what sums, masks, products and
  /// shifts of these keep.
  unsigned knownTrailingZeros(Value V, unsigned Depth) const;
  /// Bits a selector assembled from comparison results can set. A null
  /// result leaves at least one input or carry unaccounted for.
  std::optional<uint64_t> packedComparisonMask(Value V) const;
  /// The outcomes a floating comparison of two values may have, as masks
  /// of them say which hold.
  enum : int {
    RelationLess = 1,
    RelationEqual = 2,
    RelationGreater = 4,
    RelationUnordered = 8,
    RelationAll = 15
  };
  /// The comparison of \p P with \p Q that holds for the outcomes in
  /// \p Mask, written with the fewest operations.
  Value relation(int Mask, Value P, Value Q);

private:
  /// Sets \p Exposed when the slice selects a value already present inside
  /// the operand. A scalar bitwise operation can then use that value directly.
  Value bytes(Value V, unsigned Offset, unsigned Size, bool &Exposed,
              unsigned &Budget);
  /// Element \p K of what the operation \p Code makes of \p A, \p B and
  /// \p C.
  Value element(uint8_t Code, unsigned K, Value A, Value B, Value C,
                unsigned &Budget);
  bool isVector(Value V, unsigned Depth) const;
  /// \p V all over \p Size bytes.
  Value repeated(Value V, unsigned Size);
  /// \p V, which starts \p Offset bytes into a vector, with zero in the parts
  /// it is put together of that lie in none of the vector's \p Halves, a bit
  /// for each eight bytes. Of \p Entered alone where that is a block, the
  /// parts a register held there on entry.
  Value readParts(Value V, uint8_t Halves, uint32_t Entered,
                  unsigned Offset = 0);
  /// Eight bytes of what the operation \p V, \p Code, moves, from \p Offset
  /// on, where they lie beside each other in the operand as well or are one
  /// element of it repeated. NoValue otherwise.
  Value movedHalf(uint8_t Code, Value V, unsigned Offset, unsigned Size);
  /// The operation \p V on elements, \p Code, made of only as much of the
  /// registers the function was entered with as its \p Size bytes from
  /// \p Offset on read: what a register that carries a number holds above it
  /// is nothing the function was given. NoValue where it reads no more.
  Value ofParts(uint8_t Code, Value V, unsigned Offset, unsigned Size);
  /// The slice node itself, for a value no rule reads the bytes of
  /// through.
  Value slice(Value V, ValueKind Kind, unsigned Offset, unsigned Size);
  Value simplify(NdOp Opcode, unsigned Size, Value A, Value B, Value C);
  Value intern(ValueNode Node);
  Value make(ValueKind Kind, NdOp Opcode, unsigned Size, uint8_t Aux,
             uint32_t A, uint32_t B, uint32_t C);
  /// The result of \p Opcode on constants, by the shared scalar evaluator,
  /// or NoValue when it gives none.
  Value folded(NdOp Opcode, unsigned Size, Value A, Value B);
  Value simplifiedCompare(NdOp Opcode, Value A, Value B);
  Value simplifiedBool(NdOp Opcode, Value A, Value B);
  /// The value whose low bytes, widened, \p Low is and whose others, moved
  /// into their place, \p High is, or NoValue.
  Value rejoined(Value Low, Value High) const;
  /// The value \p Low is widened with zeros, where \p High is its sign
  /// spread over the other half and moved into place: the two are that
  /// value widened by its sign. NoValue otherwise.
  Value signJoined(Value Low, Value High) const;
  /// \p V as a difference Left - Right, when it is one.
  bool asDifference(Value V, Value &Left, Value &Right);
  /// Bit \p Bit of \p V as a truth value or a constant of one byte, where
  /// the operations that made \p V say which, looking \p Depth deep; NoValue
  /// otherwise.
  Value truthBit(Value V, unsigned Bit, unsigned Depth);
  /// The outcomes of comparing \p P with \p Q for which the truth value
  /// \p V holds, as a mask of RelationLess, RelationEqual, RelationGreater
  /// and RelationUnordered, where \p V is made of floating comparisons of
  /// that one pair; -1 otherwise. \p P and \p Q are set by the first
  /// comparison found, the lower value first, where they are NoValue.
  int relationMask(Value V, Value &P, Value &Q, unsigned Depth);
  /// \p V with every choice by the truth value \p Cond inside it made as
  /// \p Holds says, and \p Cond itself that truth value, through at most
  /// \p Budget operations.
  Value assumed(Value V, Value Cond, bool Holds, unsigned &Budget);
  /// \p N, made of a frame address cut to a pointer's width, moved by
  /// \p Added, as a value of \p Size bytes: the frame address it is where
  /// the stack lies in a window pointers that narrow reach
  /// (setStackWindow()), or NoValue.
  Value intoStackWindow(const ValueNode &N, unsigned Size, uint64_t Added);
  void rebuildIndex(size_t Slots);

  unsigned AddressBytes = 8;
  bool LittleEndian = true;
  uint8_t SignedPointerBytes = 0;
  uint64_t StackWindowBase = 0;
  unsigned StackWindowBytes = 0;
  bool NamesRepeated = false;
  uint32_t EntryBlock = UINT32_MAX;
  /// assumed() is rewriting: a choice it makes is not rewritten again.
  bool Assuming = false;
  /// A general lookup or a rebuild includes every earlier first read.
  bool IndexEntries = false;
  std::vector<ValueNode> Nodes;
  uint64_t WatchFirst = 0;
  uint64_t WatchSize = 0;
  std::vector<Value> Watched;
  std::vector<Value> LowEntryReads;
  std::vector<Value> LowArithmetic;
  std::vector<Value> Loads;
  std::vector<Value> Pieces;
  /// Each named operation, in the order they were made, with its lanes.
  struct NamedOperation {
    Value Named = NoValue;
    Value Lanes = NoValue;
  };
  std::vector<NamedOperation> NamedLanes;
  /// By value: a constant inside the watched range that only counter()
  /// has made.
  std::vector<uint8_t> OnlyCounted;
  /// Open-addressed index by content. First reads of incoming cells can
  /// stay out until a general lookup. NoValue marks an empty slot.
  std::vector<Value> Index;
};

/// What an operation says of the numbers it works on, by its opcode: a set of
/// the values below.
extern const std::array<uint8_t, 256> OperationNumbers;
enum : uint8_t { ProducesFloat = 1, ReadsFloat = 2, ReadsInteger = 4 };
inline uint8_t numbersOf(NdOp Op) {
  return OperationNumbers[static_cast<uint8_t>(Op)];
}
/// Whether operation \p Op computes a floating value of its own width.
inline bool producesFloat(NdOp Op) { return numbersOf(Op) & ProducesFloat; }
/// Whether operation \p Op reads its operands as floating values.
inline bool readsFloat(NdOp Op) { return numbersOf(Op) & ReadsFloat; }
/// Whether operation \p Op reads its operands as integers, as one that only
/// moves, masks or shifts bits does not say.
inline bool readsInteger(NdOp Op) { return numbersOf(Op) & ReadsInteger; }

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTVALUE_H
