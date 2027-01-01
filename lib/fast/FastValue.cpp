//===- FastValue.cpp - Values of the fast route ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast route's value graph: interning and the identities applied when a
/// node is made.
///
//===----------------------------------------------------------------------===//

#include "FastValue.h"

#include "neverd/fast/Limits.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowScalarConstant.h"

#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/MathExtras.h"

#include <cassert>
#include <cstring>
#include <utility>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// The sum is none of the kinds a constant has: it moves with the image
/// twice over.
constexpr uint8_t NoAddressKind = 0xff;

/// What the sum of two constants is to the image, from what each is: an
/// address and a number make an address, an address and a negated one a
/// number.
uint8_t addressSum(uint8_t A, uint8_t B) {
  const int Count =
      (A == ValueGraph::IsAddress) - (A == ValueGraph::NegatedAddress) +
      (B == ValueGraph::IsAddress) - (B == ValueGraph::NegatedAddress);
  return Count == 1    ? ValueGraph::IsAddress
         : Count == -1 ? ValueGraph::NegatedAddress
         : Count == 0  ? ValueGraph::NotAddress
                       : NoAddressKind;
}

uint8_t addressNegated(uint8_t A) {
  return A == ValueGraph::IsAddress        ? ValueGraph::NegatedAddress
         : A == ValueGraph::NegatedAddress ? ValueGraph::IsAddress
                                           : ValueGraph::NotAddress;
}

uint64_t maskOf(unsigned Size) {
  return Size >= 8 ? ~uint64_t{0} : (uint64_t{1} << (Size * 8)) - 1;
}

// Mix the upper bits of each word down before multiplying. Otherwise
// regularly spaced addresses in A can all start in the same index slot.
uint64_t hashOf(const ValueNode &N) {
  uint64_t Words[2];
  std::memcpy(Words, &N, sizeof Words);
  const uint64_t H = ((Words[0] ^ (Words[0] >> 29)) * 0x9E3779B97F4A7C15ULL) ^
                     ((Words[1] ^ (Words[1] >> 29)) * 0xBF58476D1CE4E5B9ULL);
  return H ^ (H >> 32);
}

static_assert(sizeof(ValueNode) == 16,
              "a node is compared as two words with no padding between");

bool sameNode(const ValueNode &L, const ValueNode &R) {
  uint64_t Left[2], Right[2];
  std::memcpy(Left, &L, sizeof Left);
  std::memcpy(Right, &R, sizeof Right);
  return Left[0] == Right[0] && Left[1] == Right[1];
}

size_t valueIndexSlots(size_t Expected) {
  size_t Slots = fast::limits::kInitialValueIndexSlots;
  while (Slots < Expected * 2)
    Slots *= 2;
  return Slots;
}

} // namespace

static constexpr uint8_t numbersRead(NdOp Op) {
  switch (Op) {
  case NdOp::FLOAT_ADD:
  case NdOp::FLOAT_SUB:
  case NdOp::FLOAT_MULT:
  case NdOp::FLOAT_DIV:
  case NdOp::FLOAT_NEG:
  case NdOp::FLOAT_ABS:
  case NdOp::FLOAT_SQRT:
  case NdOp::FLOAT_CEIL:
  case NdOp::FLOAT_FLOOR:
  case NdOp::FLOAT_ROUND:
  case NdOp::FLOAT_ROUNDEVEN:
  case NdOp::FLOAT_MIN:
  case NdOp::FLOAT_MAX:
  case NdOp::FLOAT_MINNUM:
  case NdOp::FLOAT_MAXNUM:
  case NdOp::FLOAT_FMA:
  case NdOp::FLOAT_FLOAT2FLOAT:
    return ProducesFloat | ReadsFloat;
  case NdOp::FLOAT_INT2FLOAT:
  case NdOp::FLOAT_UINT2FLOAT:
    return ProducesFloat | ReadsInteger;
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
  case NdOp::FLOAT_ISNAN:
  case NdOp::FLOAT_TRUNC:
  case NdOp::FLOAT_FLOAT2INT:
  case NdOp::FLOAT_FLOAT2UINT:
    return ReadsFloat;
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_DIV:
  case NdOp::INT_SDIV:
  case NdOp::INT_REM:
  case NdOp::INT_SREM:
  case NdOp::INT_SEXT:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
    return ReadsInteger;
  default:
    return 0;
  }
}

constinit const std::array<uint8_t, 256> fast::OperationNumbers = [] {
  std::array<uint8_t, 256> Of{};
  for (unsigned Op = 0; Op != static_cast<unsigned>(NdOp::_COUNT); ++Op)
    Of[Op] = numbersRead(static_cast<NdOp>(Op));
  return Of;
}();

ValueGraph::ValueGraph() { clear(); }

void ValueGraph::clear(size_t Expected) {
  const size_t Slots = valueIndexSlots(Expected);
  // The workers see the largest functions first. Reclaim excess storage
  // once a function fits the initial index, keeping it across large walks.
  if (Slots == limits::kInitialValueIndexSlots) {
    if (Nodes.capacity() > limits::kRetainedValueNodes)
      std::vector<ValueNode>().swap(Nodes);
    if (Index.capacity() > 2 * limits::kRetainedValueNodes)
      std::vector<Value>().swap(Index);
  }
  Nodes.clear();
  // The same estimate that sizes the index avoids copying a large
  // growing node array. Small walks reuse the existing allocation.
  if (Expected > limits::kRetainedValueNodes)
    Nodes.reserve(Expected + 1);
  Nodes.emplace_back();
  Watched.clear();
  LowEntryReads.clear();
  LowArithmetic.clear();
  Loads.clear();
  Pieces.clear();
  NamedLanes.clear();
  OnlyCounted.clear();
  IndexEntries = false;
  Index.assign(Slots, NoValue);
}

void ValueGraph::rebuildIndex(size_t Slots) {
  // Rebuild from the dense node list, keeping node numbers unchanged.
  if (!Slots)
    Slots = valueIndexSlots(Nodes.size());
  Index.assign(Slots, NoValue);
  IndexEntries = true;
  const size_t Mask = Index.size() - 1;
  for (size_t V = 1; V < Nodes.size(); ++V) {
    size_t Slot = hashOf(Nodes[V]) & Mask;
    while (Index[Slot] != NoValue)
      Slot = (Slot + 1) & Mask;
    Index[Slot] = static_cast<Value>(V);
  }
}

Value ValueGraph::intern(ValueNode Node) {
  // Nodes includes the sentinel, so its size counts the next insertion.
  if (Nodes.size() > Index.size() / 2)
    rebuildIndex(Index.size() * 2);
  const size_t Mask = Index.size() - 1;
  size_t Slot = hashOf(Node) & Mask;
  for (Value Held; (Held = Index[Slot]) != NoValue; Slot = (Slot + 1) & Mask)
    if (sameNode(Nodes[Held], Node))
      return Held;
  const Value V = static_cast<Value>(Nodes.size());
  Nodes.push_back(Node);
  Index[Slot] = V;
  return V;
}

Value ValueGraph::make(ValueKind Kind, NdOp Opcode, unsigned Size, uint8_t Aux,
                       uint32_t A, uint32_t B, uint32_t C) {
  ValueNode Node;
  Node.Kind = Kind;
  Node.Opcode = Opcode;
  Node.Size = static_cast<uint8_t>(Size);
  Node.Aux = Aux;
  Node.A = A;
  Node.B = B;
  Node.C = C;
  return intern(Node);
}

Value ValueGraph::constant(uint64_t Bits, unsigned Size, uint8_t Provenance) {
  Bits &= maskOf(Size);
  if (Bits - WatchFirst >= WatchSize)
    return make(ValueKind::Constant, NdOp::NOP, Size, Provenance,
                static_cast<uint32_t>(Bits), static_cast<uint32_t>(Bits >> 32),
                0);
  const size_t Before = Nodes.size();
  const Value V =
      make(ValueKind::Constant, NdOp::NOP, Size, Provenance,
           static_cast<uint32_t>(Bits), static_cast<uint32_t>(Bits >> 32), 0);
  if (Nodes.size() != Before) {
    Watched.push_back(V);
  } else if (V < OnlyCounted.size() && OnlyCounted[V]) {
    OnlyCounted[V] = 0;
    Watched.push_back(V);
  }
  return V;
}

Value ValueGraph::counter(uint64_t Bits, unsigned Size, uint8_t Provenance) {
  Bits &= maskOf(Size);
  const size_t Before = Nodes.size();
  const Value V =
      make(ValueKind::Constant, NdOp::NOP, Size, Provenance,
           static_cast<uint32_t>(Bits), static_cast<uint32_t>(Bits >> 32), 0);
  if (Nodes.size() != Before && Bits - WatchFirst < WatchSize) {
    if (OnlyCounted.size() <= V)
      OnlyCounted.resize(V + 1, 0);
    OnlyCounted[V] = 1;
  }
  return V;
}

Value ValueGraph::stack(int64_t Offset, unsigned Size, uint32_t After) {
  const uint64_t Bits = static_cast<uint64_t>(Offset);
  return make(ValueKind::Stack, NdOp::NOP, Size, 0, static_cast<uint32_t>(Bits),
              static_cast<uint32_t>(Bits >> 32), After);
}

Value ValueGraph::entryOnFirstCellRead(uint32_t Cell, uint32_t Block,
                                       unsigned Size) {
  if (IndexEntries || Nodes.size() > Index.size() / 2)
    return entry(Cell, Block, Size);
  const auto V = static_cast<Value>(Nodes.size());
  Nodes.push_back({ValueKind::Entry, NdOp::NOP, static_cast<uint8_t>(Size), 0,
                   Cell, Block, 0});
  return V;
}

Value ValueGraph::entry(uint32_t Cell, uint32_t Block, unsigned Size) {
  // A landing pad can name a shared cell and a jump resolver can ask
  // about a predecessor. Include all first reads before looking one up.
  // When the next insertion grows the table, intern does this itself.
  if (!IndexEntries && Nodes.size() <= Index.size() / 2)
    rebuildIndex(Index.size());
  return make(ValueKind::Entry, NdOp::NOP, Size, 0, Cell, Block, 0);
}

Value ValueGraph::load(Value Address, uint32_t Order, unsigned Size,
                       uint8_t Space) {
  const size_t Before = Nodes.size();
  const Value Read =
      make(ValueKind::Load, NdOp::NOP, Size, Space, Address, Order, 0);
  if (Nodes.size() != Before)
    Loads.push_back(Read);
  return Read;
}

Value ValueGraph::result(uint32_t Statement, uint32_t Number, unsigned Size) {
  return make(ValueKind::Result, NdOp::NOP, Size, 0, Statement, Number, 0);
}

Value ValueGraph::clobbered(uint32_t Statement, uint32_t Cell, unsigned Size) {
  return make(ValueKind::Clobbered, NdOp::NOP, Size, 0, Statement, Cell, 0);
}

/// The number \p Bits, a signed integer or a floating number of \p FromBytes
/// as conversion \p Opcode reads it, in the floating format of \p ToBytes,
/// where that holds it exactly: it is then the same whatever the rounding,
/// and the conversion raises no flag. A subnormal number may be read as zero
/// and raises a flag of its own.
static std::optional<uint64_t> exactConversion(NdOp Opcode, uint64_t Bits,
                                               unsigned FromBytes,
                                               unsigned ToBytes) {
  const auto Format = [](unsigned Bytes) -> const llvm::fltSemantics * {
    return Bytes == 4   ? &llvm::APFloat::IEEEsingle()
           : Bytes == 8 ? &llvm::APFloat::IEEEdouble()
                        : nullptr;
  };
  const llvm::fltSemantics *To = Format(ToBytes);
  if (!To)
    return std::nullopt;
  constexpr auto Nearest = llvm::APFloat::rmNearestTiesToEven;
  const llvm::APInt Source(FromBytes * 8, Bits);
  if (Opcode == NdOp::FLOAT_INT2FLOAT) {
    llvm::APFloat Made(*To);
    if (Made.convertFromAPInt(Source, /*IsSigned=*/true, Nearest) !=
        llvm::APFloat::opOK)
      return std::nullopt;
    return Made.bitcastToAPInt().getZExtValue();
  }
  const llvm::fltSemantics *From = Format(FromBytes);
  if (!From)
    return std::nullopt;
  llvm::APFloat Made(*From, Source);
  bool Inexact = false;
  if (Made.isNaN() || Made.isDenormal() ||
      Made.convert(*To, Nearest, &Inexact) != llvm::APFloat::opOK || Inexact ||
      Made.isDenormal())
    return std::nullopt;
  return Made.bitcastToAPInt().getZExtValue();
}

Value ValueGraph::folded(NdOp Opcode, unsigned Size, Value A, Value B) {
  if (Size > 8 || !isConstant(A) || Nodes[A].Size > 8 ||
      (B != NoValue && (!isConstant(B) || Nodes[B].Size > 8)))
    return NoValue;
  // An address is known up to where the image is loaded. Moved by a
  // number it is an address again and two of them compare and subtract to
  // numbers; anything else of one stays an operation on it.
  const uint8_t KindA = Nodes[A].Aux;
  const uint8_t KindB = B != NoValue ? Nodes[B].Aux : uint8_t(NotAddress);
  uint8_t Kind = NotAddress;
  if (KindA != NotAddress || KindB != NotAddress) {
    const bool FullAddress = Size == AddressBytes ||
                             (SignedPointerBytes && Size == SignedPointerBytes);
    switch (Opcode) {
    case NdOp::COPY:
      Kind = KindA;
      break;
    case NdOp::INT_SEXT:
      if (!SignedPointerBytes || Size != AddressBytes ||
          Nodes[A].Size != SignedPointerBytes || KindA != IsAddress)
        return NoValue;
      Kind = IsAddress;
      break;
    case NdOp::INT_ADD:
      Kind = FullAddress ? addressSum(KindA, KindB) : NoAddressKind;
      break;
    case NdOp::INT_SUB:
      Kind = FullAddress ? addressSum(KindA, addressNegated(KindB))
                         : NoAddressKind;
      break;
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
      Kind = KindA == KindB ? uint8_t(NotAddress) : NoAddressKind;
      break;
    case NdOp::INT_AND: {
      // A mask that keeps every bit from the image's alignment up clears
      // the same low bits of an address wherever the image is loaded.
      const Value Mask = KindA == IsAddress ? B : A;
      const uint64_t Low =
          llvm::maskTrailingOnes<uint64_t>(fast::limits::kImageAlignmentBits);
      Kind = Size == AddressBytes &&
                     (KindA == IsAddress) != (KindB == IsAddress) &&
                     Nodes[Mask].Aux == NotAddress &&
                     (constantBits(Mask) | Low) ==
                         llvm::maskTrailingOnes<uint64_t>(Size * 8)
                 ? uint8_t(IsAddress)
                 : NoAddressKind;
      break;
    }
    default:
      Kind = NoAddressKind;
      break;
    }
    if (Kind == NoAddressKind)
      return NoValue;
  }
  // Two numbers side by side, the first the high one, are one number.
  if (Opcode == NdOp::CONCAT && B != NoValue) {
    const unsigned LowBits = Nodes[B].Size * 8;
    return constant((LowBits >= 64 ? 0 : constantBits(A) << LowBits) |
                        constantBits(B),
                    Size);
  }
  LowOp Op;
  Op.Opcode = Opcode;
  Op.Output = NdVar::tmp(0, static_cast<uint16_t>(Size));
  Op.addInput(NdVar::cst(constantBits(A), Nodes[A].Size));
  if (B != NoValue)
    Op.addInput(NdVar::cst(constantBits(B), Nodes[B].Size));
  const std::optional<uint64_t> Result =
      lowScalarConstantResult(Op, [](const NdVar &Input) {
        return Input.isConst() ? std::optional<uint64_t>(Input.Offset)
                               : std::nullopt;
      });
  if (!Result)
    return NoValue;
  return constant(*Result, Size, Kind);
}

Value ValueGraph::intoStackWindow(const ValueNode &N, unsigned Size,
                                  uint64_t Added) {
  // A frame address cut to a pointer's width.
  const auto Cut = [&](const ValueNode &M) -> Value {
    if (M.Kind != ValueKind::Operation || M.Opcode != NdOp::SUBBYTES ||
        M.Size != StackWindowBytes || constantBits(M.B) != 0)
      return NoValue;
    return Nodes[M.A].Kind == ValueKind::Stack ? M.A : NoValue;
  };
  // Cut, then moved: the cut of the frame address moved as far, as the low
  // bytes of a sum are those of the sum of the low bytes.
  if (Size == StackWindowBytes) {
    const Value Frame = Cut(N);
    if (Frame == NoValue || Size >= 8)
      return NoValue;
    const unsigned Shift = 64 - Size * 8;
    const int64_t By = static_cast<int64_t>(Added << Shift) >> Shift;
    return bytes(
        stack(stackOffset(Frame) + By, Nodes[Frame].Size, Nodes[Frame].C), 0,
        StackWindowBytes);
  }
  // Cut, widened again and moved back into the window: the frame address,
  // as the stack lies within the window.
  if (N.Kind != ValueKind::Operation || N.Opcode != NdOp::INT_ZEXT ||
      Size != AddressBytes || N.Size != Size)
    return NoValue;
  const Value Frame = Cut(Nodes[N.A]);
  if (Frame == NoValue || Nodes[Frame].Size != Size ||
      Added < StackWindowBase ||
      Added - StackWindowBase >= (uint64_t(1) << (8 * StackWindowBytes)))
    return NoValue;
  return stack(stackOffset(Frame) + int64_t(Added - StackWindowBase), Size,
               Nodes[Frame].C);
}

bool ValueGraph::asDifference(Value V, Value &Left, Value &Right) {
  const ValueNode N = Nodes[V];
  if (N.Kind != ValueKind::Operation)
    return false;
  if (N.Opcode == NdOp::INT_SUB) {
    Left = N.A;
    Right = N.B;
    return true;
  }
  if (N.Opcode == NdOp::INT_ADD && isConstant(N.B) && N.Size <= 8) {
    Left = N.A;
    Right = constant(uint64_t{0} - constantBits(N.B), N.Size,
                     addressNegated(Nodes[N.B].Aux));
    return true;
  }
  return false;
}

Value ValueGraph::bytes(Value V, unsigned Offset, unsigned Size) {
  unsigned Budget = limits::kMaxByteSliceNodes;
  bool Exposed = false;
  return bytes(V, Offset, Size, Exposed, Budget);
}

Value ValueGraph::bytes(Value V, unsigned Offset, unsigned Size, bool &Exposed,
                        unsigned &Budget) {
  const ValueNode N = Nodes[V];
  assert(Offset + Size <= N.Size && "bytes beyond the value");
  if (Offset == 0 && Size == N.Size) {
    Exposed = true;
    return V;
  }
  // A saved ABI pointer keeps the address only when widening it back
  // with its sign gives the whole register. Other slices of an address
  // move with the image.
  if (N.Kind == ValueKind::Constant && N.Aux == IsAddress &&
      SignedPointerBytes && Offset == 0 && Size == SignedPointerBytes &&
      N.Size == AddressBytes) {
    const uint64_t Bits = constantBits(V);
    if (uint64_t(llvm::SignExtend64(Bits, Size * 8)) == Bits)
      return constant(Bits, Size, IsAddress);
  }
  if (N.Kind == ValueKind::Constant && N.Aux == NotAddress) {
    const uint64_t Bits = constantBits(V);
    return constant(Offset >= 8 ? 0 : Bits >> (Offset * 8), Size);
  }
  // Distributing across a shared graph can revisit the same operand on
  // both sides at every level. Retain the slice once its work is spent.
  if (!Budget)
    return slice(V, N.Kind, Offset, Size);
  --Budget;
  if (N.Kind == ValueKind::Operation) {
    const unsigned Inner = Nodes[N.A].Size;
    switch (N.Opcode) {
    case NdOp::INT_ZEXT:
      if (Offset + Size <= Inner)
        return bytes(N.A, Offset, Size, Exposed, Budget);
      if (Offset >= Inner)
        return constant(0, Size);
      if (Offset == 0)
        return operation(NdOp::INT_ZEXT, Size, N.A);
      break;
    case NdOp::INT_SEXT:
      if (Offset + Size <= Inner)
        return bytes(N.A, Offset, Size, Exposed, Budget);
      if (Offset == 0)
        return operation(NdOp::INT_SEXT, Size, N.A);
      break;
    case NdOp::SUBBYTES:
      return bytes(N.A, static_cast<unsigned>(constantBits(N.B)) + Offset, Size,
                   Exposed, Budget);
    // The low bytes of a sum or a product are made of the low bytes of its
    // operands alone: where one of those is the part of a register that was
    // written last, what stood above it does not count.
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_MULT:
      if (Offset == 0 && N.B != NoValue && N.Size <= 8 && Inner == N.Size &&
          Nodes[N.B].Size == N.Size &&
          readsLowWritten(V, Size, fast::limits::kMaxLowWrittenDepth)) {
        const Value Left = bytes(N.A, 0, Size, Exposed, Budget);
        const Value Right = bytes(N.B, 0, Size, Exposed, Budget);
        return operation(N.Opcode, Size, Left, Right);
      }
      break;
    case NdOp::INT_LEFT:
      if (Offset == 0 && N.Size <= 8 && Inner == N.Size &&
          readsLowWritten(V, Size, fast::limits::kMaxLowWrittenDepth))
        if (const std::optional<uint64_t> By = asConstant(N.B);
            By && *By < Size * 8)
          return operation(NdOp::INT_LEFT, Size,
                           bytes(N.A, 0, Size, Exposed, Budget),
                           constant(*By, Size));
      break;
    // A choice between two numbers chooses between their bytes.
    case NdOp::SELECT:
      if (N.B != NoValue && N.C != NoValue && asConstant(N.B) &&
          asConstant(N.C) && Nodes[N.B].Aux == NotAddress &&
          Nodes[N.C].Aux == NotAddress)
        return operation(NdOp::SELECT, Size, N.A,
                         bytes(N.B, Offset, Size, Exposed, Budget),
                         bytes(N.C, Offset, Size, Exposed, Budget));
      break;
    case NdOp::CONCAT: {
      const unsigned Low = Nodes[N.B].Size;
      if (Offset + Size <= Low)
        return bytes(N.B, Offset, Size, Exposed, Budget);
      if (Offset >= Low)
        return bytes(N.A, Offset - Low, Size, Exposed, Budget);
      // Bytes of both halves are the bytes of each, side by side.
      bool Ignored = false;
      const Value Upper = bytes(N.A, 0, Offset + Size - Low, Ignored, Budget);
      return joined(Upper, bytes(N.B, Offset, Low - Offset, Ignored, Budget));
    }
    // Bitwise operations act independently on each byte. For scalar operands,
    // distribute a slice when it exposes a value or a constant on either side.
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
      if (N.B != NoValue && Inner == N.Size && Nodes[N.B].Size == N.Size &&
          Size <= 8) {
        if (N.Size > 8) {
          bool Ignored = false;
          const Value Left = bytes(N.A, Offset, Size, Ignored, Budget);
          const Value Right = bytes(N.B, Offset, Size, Ignored, Budget);
          return operation(N.Opcode, Size, Left, Right);
        }
        const auto MaySimplify = [&](Value X) {
          const ValueNode &M = Nodes[X];
          if (M.Kind == ValueKind::Constant || M.Kind == ValueKind::Piece)
            return true;
          if (M.Kind != ValueKind::Operation)
            return false;
          switch (M.Opcode) {
          case NdOp::INT_AND:
          case NdOp::INT_OR:
          case NdOp::INT_XOR:
          case NdOp::INT_ZEXT:
          case NdOp::INT_SEXT:
          case NdOp::INT_LEFT:
          case NdOp::INT_RIGHT:
          case NdOp::CONCAT:
          case NdOp::SUBBYTES:
            return true;
          default:
            return false;
          }
        };
        if (MaySimplify(N.A) || MaySimplify(N.B)) {
          bool OperandExposed = false;
          const Value Right = bytes(N.B, Offset, Size, OperandExposed, Budget);
          const Value Left = bytes(N.A, Offset, Size, OperandExposed, Budget);
          if (OperandExposed || isConstant(Left) || isConstant(Right)) {
            Exposed |= OperandExposed;
            return operation(N.Opcode, Size, Left, Right);
          }
        }
      }
      break;
    case NdOp::INTRINSIC: {
      if (const uint8_t Code =
              N.Aux & ElementNames ? N.Aux & ~ElementNames : 0) {
        if (Code == kRepeatedElement) {
          const unsigned One = Nodes[N.A].Size, In = Offset % One;
          if (In + Size <= One)
            return bytes(N.A, In, Size, Exposed, Budget);
          if (In || Size % One || !llvm::isPowerOf2_32(Size / One))
            break;
          return repeated(N.A, Size);
        }
        const unsigned Bytes = elementBytes(Code), K = Offset / Bytes;
        if (elementOperation(Code).makesMask()) {
          // No bit is set past those of the elements.
          if (Offset * 8 * Bytes >= Nodes[N.A].Size)
            return constant(0, Size);
          break;
        }
        if (Offset + Size > (K + 1) * Bytes) {
          if (const Value Half = movedHalf(Code, V, Offset, Size);
              Half != NoValue)
            return Half;
          if (const Value Part = ofParts(Code, V, Offset, Size);
              Part != NoValue)
            return bytes(Part, Offset, Size, Exposed, Budget);
          break;
        }
        const Value One = element(Code, K, N.A, N.B, N.C, Budget);
        const Value Part = bytes(One, Offset - K * Bytes, Size);
        Exposed = true;
        return Part;
      }
      const Value Lane = bytes(lanesOf(V), Offset, Size, Exposed, Budget);
      if (!isOperation(Lane, NdOp::CONCAT))
        return Lane;
      break;
    }
    default:
      break;
    }
  }
  if (N.Kind == ValueKind::Piece) {
    const unsigned Begin = N.C, End = N.C + Nodes[N.B].Size;
    if (Offset >= Begin && Offset + Size <= End)
      return bytes(N.B, Offset - Begin, Size, Exposed, Budget);
    if (Offset + Size <= Begin || Offset >= End)
      return bytes(N.A, Offset, Size, Exposed, Budget);
  }
  return slice(V, N.Kind, Offset, Size);
}

Value ValueGraph::slice(Value V, ValueKind Kind, unsigned Offset,
                        unsigned Size) {
  const Value At = constant(Offset, 4);
  const size_t Before = Nodes.size();
  const Value Slice =
      make(ValueKind::Operation, NdOp::SUBBYTES, Size, 0, V, At, 0);
  if (Offset == 0 && Nodes.size() != Before) {
    if (Kind == ValueKind::Entry)
      LowEntryReads.push_back(V);
    else if (Kind == ValueKind::Operation && Nodes[V].Size > 4 &&
             lowOfLow(Nodes[V].Opcode))
      LowArithmetic.push_back(V);
  }
  return Slice;
}

Value ValueGraph::zeroExtended(Value V, unsigned Size) {
  return Nodes[V].Size == Size ? V : operation(NdOp::INT_ZEXT, Size, V);
}

bool ValueGraph::lowBytesWritten(Value V, Value &Old, Value &New) const {
  const ValueNode &N = node(V);
  if (N.Kind == ValueKind::Piece) {
    if (N.C != 0)
      return false;
    Old = N.A;
    New = N.B;
    return true;
  }
  if (N.Kind != ValueKind::Operation || N.Opcode != NdOp::INT_OR ||
      N.B == NoValue || N.Size > 8)
    return false;
  const uint64_t Ones =
      N.Size == 8 ? ~uint64_t(0) : (uint64_t(1) << (N.Size * 8)) - 1;
  const auto Replaced = [&](Value Kept, Value Written) {
    const ValueNode &K = node(Kept);
    const ValueNode &W = node(Written);
    if (K.Kind != ValueKind::Operation || K.Opcode != NdOp::INT_AND ||
        K.B == NoValue || !isConstant(K.B) || node(K.B).Aux != NotAddress ||
        W.Kind != ValueKind::Operation || W.Opcode != NdOp::INT_ZEXT)
      return false;
    const unsigned Low = node(W.A).Size;
    if (Low >= N.Size ||
        constantBits(K.B) != (Ones & ~((uint64_t(1) << (Low * 8)) - 1)))
      return false;
    Old = K.A;
    New = W.A;
    return true;
  };
  return Replaced(N.A, N.B) || Replaced(N.B, N.A);
}

Value ValueGraph::lowWritten(Value V, unsigned Bytes) const {
  const ValueNode *N = &Nodes[V];
  while (N->Kind == ValueKind::Operation &&
         (N->Opcode == NdOp::INT_ZEXT || N->Opcode == NdOp::INT_SEXT ||
          (N->Opcode == NdOp::SUBBYTES && constantBits(N->B) == 0)) &&
         Nodes[N->A].Size >= Bytes)
    N = &Nodes[N->A];
  return N->Kind == ValueKind::Piece && N->C == 0 && Nodes[N->B].Size >= Bytes
             ? N->B
             : NoValue;
}

bool ValueGraph::readsLowWritten(Value V, unsigned Bytes,
                                 unsigned Depth) const {
  if (lowWritten(V, Bytes) != NoValue)
    return true;
  const ValueNode &N = Nodes[V];
  if (Depth == 0 || N.Kind != ValueKind::Operation || N.Size > 8)
    return false;
  switch (N.Opcode) {
  case NdOp::SUBBYTES:
    if (constantBits(N.B) != 0)
      return false;
    [[fallthrough]];
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    return Nodes[N.A].Size >= Bytes && readsLowWritten(N.A, Bytes, Depth - 1);
  case NdOp::INT_LEFT:
    return isConstant(N.B) && readsLowWritten(N.A, Bytes, Depth - 1);
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
    return N.B != NoValue && (readsLowWritten(N.A, Bytes, Depth - 1) ||
                              readsLowWritten(N.B, Bytes, Depth - 1));
  default:
    return false;
  }
}

Value ValueGraph::lowOnly(Value V) const {
  const ValueNode *N = &Nodes[V];
  // A copy of the register's low half widens it.
  if (N->Kind == ValueKind::Operation && N->Opcode == NdOp::INT_ZEXT)
    N = &Nodes[N->A];
  if (N->Kind == ValueKind::Operation && N->Opcode == NdOp::SUBBYTES &&
      constantBits(N->B) == 0)
    N = &Nodes[N->A];
  return N->Kind == ValueKind::Piece && N->Aux == LowOnly ? N->B : NoValue;
}

Value ValueGraph::piece(Value Old, Value New, unsigned Offset, uint8_t Rest) {
  const ValueNode O = Nodes[Old];
  const unsigned Width = Nodes[New].Size;
  assert(Offset + Width <= O.Size && "piece beyond the value");
  if (Offset == 0 && Width == O.Size)
    return New;
  // A later write of the same bytes replaces the earlier one.
  if (O.Kind == ValueKind::Piece && O.C == Offset && Nodes[O.B].Size == Width)
    Old = O.A;
  // Two writes that together cover the value, as a register pair's two
  // bytes written in turn, leave nothing of what it held.
  if (O.Kind == ValueKind::Piece && Nodes[O.B].Size + Width == O.Size) {
    const Value Earlier = O.B;
    if (O.C == 0 && Offset == Nodes[Earlier].Size)
      return joined(New, Earlier);
    if (Offset == 0 && O.C == Width)
      return joined(Earlier, New);
  }
  if (isConstant(Old) && isConstant(New) && O.Size <= 8 &&
      O.Aux == NotAddress && Nodes[New].Aux == NotAddress) {
    const uint64_t Mask = maskOf(Width) << (Offset * 8);
    return constant((constantBits(Old) & ~Mask) |
                        (constantBits(New) << (Offset * 8)),
                    O.Size);
  }
  const size_t Before = Nodes.size();
  const Value Made =
      make(ValueKind::Piece, NdOp::NOP, O.Size, Rest, Old, New, Offset);
  if (Nodes.size() != Before)
    Pieces.push_back(Made);
  return Made;
}

Value ValueGraph::named(uint8_t Name, Value Lanes, Value A, Value B, Value C) {
  // One number, or what already has a name, needs none.
  const Value Several =
      isOperation(Lanes, NdOp::INT_ZEXT) ? Nodes[Lanes].A : Lanes;
  if (!isOperation(Several, NdOp::CONCAT))
    return Lanes;
  const size_t Before = Nodes.size();
  const Value V = make(ValueKind::Operation, NdOp::INTRINSIC, Nodes[Lanes].Size,
                       Name, A, B, C);
  if (Nodes.size() != Before)
    NamedLanes.push_back({V, Lanes});
  return V;
}

Value ValueGraph::element(uint8_t Code, unsigned K, Value A, Value B, Value C,
                          unsigned &Budget) {
  const unsigned Bytes = elementBytes(Code);
  const ElementOperation &Op = elementOperation(Code);
  const auto Of = [&](Value V) {
    bool Ignored = false;
    return Nodes[V].Size == Bytes ? V
                                  : bytes(V, K * Bytes, Bytes, Ignored, Budget);
  };
  const auto Selected = [&](Value Mask) {
    const unsigned Size = Nodes[Mask].Size;
    const Value Down =
        K ? operation(NdOp::INT_RIGHT, Size, Mask, constant(K, Size)) : Mask;
    return bytes(operation(NdOp::INT_AND, Size, Down, constant(1, Size)), 0, 1);
  };
  const auto Choice = [&](Value Condition, Value Then, Value Else) {
    return operation(NdOp::SELECT, Bytes, Condition, Then, Else);
  };
  const auto Zero = [&] { return constant(0, Bytes); };
  const auto Ones = [&] { return constant(maskOf(Bytes), Bytes); };
  switch (Op.Does) {
  case ElementOperation::Each:
    return operation(Op.Opcode, Bytes, Of(A), Of(B));
  case ElementOperation::Equal:
    return Choice(operation(NdOp::INT_EQUAL, 1, Of(A), Of(B)), Ones(), Zero());
  case ElementOperation::Greater:
    return Choice(operation(NdOp::INT_SLESS, 1, Of(B), Of(A)), Ones(), Zero());
  case ElementOperation::Least:
  case ElementOperation::Greatest: {
    const Value X = Of(A), Y = Of(B);
    const Value Less = operation(Op.Opcode, 1, X, Y);
    return Op.Does == ElementOperation::Least ? Choice(Less, X, Y)
                                              : Choice(Less, Y, X);
  }
  case ElementOperation::Signs:
    return Choice(Selected(A), B, Zero());
  case ElementOperation::Ones:
    return Choice(Selected(A), Ones(), Zero());
  case ElementOperation::Kept:
    return Choice(Selected(A), Of(B), Zero());
  case ElementOperation::Merged:
    return Choice(Selected(B), Of(C), Of(A));
  case ElementOperation::Low:
  case ElementOperation::High:
  case ElementOperation::Shuffled: {
    const MovedElement From = movedElement(
        Op.Does, Bytes, K,
        Op.Does == ElementOperation::Shuffled ? constantBits(B) : 0);
    bool Ignored = false;
    return bytes(From.Second ? B : A, From.Element * Bytes, Bytes, Ignored,
                 Budget);
  }
  case ElementOperation::Halves: {
    const auto Half = [&](Value V) {
      bool Ignored = false;
      return operation(Op.Opcode, Bytes,
                       bytes(V, K * Bytes, Bytes / 2, Ignored, Budget));
    };
    const Value X = Half(A);
    return operation(NdOp::INT_MULT, Bytes, X, Half(B));
  }
  case ElementOperation::Gathered: {
    // The bit of the mask that is the element's, in its lowest.
    bool Ignored = false;
    return operation(NdOp::INT_RIGHT, Bytes,
                     bytes(A, K * Bytes, Bytes, Ignored, Budget),
                     constant(Bytes * 8 - 1, Bytes));
  }
  case ElementOperation::Compared: {
    const Value X = Of(A);
    return operation(Op.Opcode, 1, X, Of(B));
  }
  case ElementOperation::Tested: {
    const Value X = Of(A);
    return operation(Op.Opcode, 1, operation(NdOp::INT_AND, Bytes, X, Of(B)),
                     Zero());
  }
  case ElementOperation::Repeated:
    return A;
  }
  llvm_unreachable("covered switch");
}

Value ValueGraph::repeatedIn(Value V) const {
  return elementsOf(V) == kRepeatedElement ? Nodes[V].A : NoValue;
}

Value ValueGraph::repeated(Value V, unsigned Size) {
  while (Nodes[V].Size < Size)
    V = joined(V, V);
  return V;
}

Value ValueGraph::readParts(Value V, uint8_t Halves, uint32_t Entered,
                            unsigned Offset) {
  const ValueNode N = Nodes[V];
  if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::CONCAT) {
    const Value Low = readParts(N.B, Halves, Entered, Offset);
    const Value High =
        readParts(N.A, Halves, Entered, Offset + Nodes[N.B].Size);
    return Low == N.B && High == N.A ? V : joined(High, Low);
  }
  if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT) {
    const Value Low = readParts(N.A, Halves, Entered, Offset);
    return Low == N.A ? V : zeroExtended(Low, N.Size);
  }
  constexpr unsigned Half = 8;
  if (Offset % Half + N.Size > Half || ((Halves >> (Offset / Half)) & 1) ||
      (Entered != UINT32_MAX && (N.Kind != ValueKind::Entry || N.B != Entered)))
    return V;
  return constant(0, N.Size);
}

Value ValueGraph::movedHalf(uint8_t Code, Value V, unsigned Offset,
                            unsigned Size) {
  const ValueNode N = Nodes[V];
  const ElementOperation &Op = elementOperation(Code);
  constexpr unsigned Half = 8;
  if (!Op.movesElements() || Size != Half || Offset % Half)
    return NoValue;
  const unsigned Bytes = elementBytes(Code), First = Offset / Bytes;
  const auto Moved = [&](unsigned K) {
    return movedElement(
        Op.Does, Bytes, First + K,
        Op.Does == ElementOperation::Shuffled ? constantBits(N.B) : 0);
  };
  const MovedElement Low = Moved(0);
  bool Same = true, Next = Low.Element * Bytes % Half == 0;
  for (unsigned K = 1; K * Bytes < Half && (Same || Next); ++K) {
    const MovedElement From = Moved(K);
    Same &= From.Second == Low.Second && From.Element == Low.Element;
    Next &= From.Second == Low.Second && From.Element == Low.Element + K;
  }
  const Value From = Low.Second ? N.B : N.A;
  if ((!Same && !Next) || Nodes[From].Size != N.Size)
    return NoValue;
  return Next ? bytes(From, Low.Element * Bytes, Half)
              : repeated(bytes(From, Low.Element * Bytes, Bytes), Half);
}
Value ValueGraph::ofParts(uint8_t Code, Value V, unsigned Offset,
                          unsigned Size) {
  const ValueNode N = Nodes[V];
  const ElementOperation &Op = elementOperation(Code);
  if (EntryBlock == UINT32_MAX || N.B == NoValue || N.C != NoValue)
    return NoValue;
  constexpr unsigned Half = 8;
  const unsigned Bytes = elementBytes(Code);
  uint8_t OfA = 0, OfB = 0;
  for (unsigned K = Offset / Bytes; K * Bytes < Offset + Size; ++K) {
    if (!Op.movesElements()) {
      OfA |= 1u << (K * Bytes / Half);
      OfB = OfA;
      continue;
    }
    const MovedElement From = movedElement(
        Op.Does, Bytes, K,
        Op.Does == ElementOperation::Shuffled ? constantBits(N.B) : 0);
    (From.Second ? OfB : OfA) |= 1u << (From.Element * Bytes / Half);
  }
  const Value A =
      Nodes[N.A].Size == N.Size ? readParts(N.A, OfA, EntryBlock) : N.A;
  const Value B =
      Nodes[N.B].Size == N.Size ? readParts(N.B, OfB, EntryBlock) : N.B;
  return A == N.A && B == N.B ? NoValue : elements(Code, N.Size, A, B);
}

bool ValueGraph::isNumbers(Value V) const {
  while (isOperation(V, NdOp::CONCAT)) {
    if (!isNumbers(Nodes[V].A))
      return false;
    V = Nodes[V].B;
  }
  while (isOperation(V, NdOp::INT_ZEXT) || repeatedIn(V) != NoValue)
    V = Nodes[V].A;
  return isConstant(V) && Nodes[V].Aux == NotAddress;
}

/// Whether \p V is a vector some instruction made or memory held as a whole,
/// and no numbers put side by side.
bool ValueGraph::isVector(Value V, unsigned Depth) const {
  const ValueNode &N = Nodes[V];
  if (N.Size < 16)
    return false;
  if (N.Kind != ValueKind::Operation)
    return N.Kind == ValueKind::Load || N.Kind == ValueKind::Result ||
           N.Kind == ValueKind::Entry;
  switch (N.Opcode) {
  case NdOp::INTRINSIC:
    return true;
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
  case NdOp::INT_NOT:
    return Depth && (isVector(N.A, Depth - 1) ||
                     (N.B != NoValue && isVector(N.B, Depth - 1)));
  case NdOp::CONCAT: {
    // The cells of a register that came into the block as they are.
    if (N.Size > 16)
      return isVector(N.B, Depth);
    const ValueNode &Low = Nodes[N.B], &High = Nodes[N.A];
    return Low.Kind == ValueKind::Entry && High.Kind == ValueKind::Entry &&
           High.A == Low.A + 1 && High.B == Low.B;
  }
  default:
    return false;
  }
}

Value ValueGraph::elements(uint8_t Code, unsigned Size, Value A, Value B,
                           Value C) {
  const ElementOperation &Op = elementOperation(Code);
  if (Op.movesElements()) {
    // What a register holds in the half the operation reads nothing of, as
    // one a number was passed in does, is no part of what it makes.
    constexpr uint8_t Low = 0x55, High = 0xaa;
    uint8_t Halves = Op.Does == ElementOperation::High ? High : Low;
    if (Op.Does == ElementOperation::Shuffled) {
      // The four numbers of two bits, by their higher ones.
      const uint64_t Upper = constantBits(B) & 0xaa;
      Halves = (Upper != 0xaa ? Low : 0) | (Upper ? High : 0);
    } else {
      B = readParts(B, Halves, UINT32_MAX);
    }
    A = readParts(A, Halves, UINT32_MAX);
  }
  // What it makes of operands that are alike all over is alike all over.
  if (const Value One = repeatedIn(A);
      One != NoValue && Nodes[One].Size <= elementBytes(Code) &&
      (Op.worksInPlace() ||
       (Op.movesElements() && (B == A || isConstant(B))))) {
    const Value Other = B == NoValue ? NoValue : repeatedIn(B);
    if (B == NoValue || Nodes[B].Size != Size ||
        (Other != NoValue && Nodes[Other].Size <= elementBytes(Code))) {
      unsigned Budget = limits::kMaxByteSliceNodes;
      return repeated(element(Code, 0, A, B, C, Budget), Size);
    }
  }
  const auto IsZero = [&](Value V) {
    return V != NoValue &&
           (isWideZero(V) || (isConstant(V) && constantBits(V) == 0));
  };
  // A sum with zero, or a shift by it, is what it is of. What two equal
  // operands or two numbers come to is said element by element: a register
  // compared with itself is all ones, taken from itself it is zero.
  bool Apart = isNumbers(A) && (B == NoValue || isNumbers(B)) &&
               (C == NoValue || isNumbers(C));
  // A register whose upper half is zero holds a number or a pair of them,
  // and what is done to those is said of each.
  const auto IsPair = [&](Value V) {
    return V == NoValue || Nodes[V].Size <= 8 || isNumbers(V) ||
           (isOperation(V, NdOp::INT_ZEXT) && Nodes[Nodes[V].A].Size <= 8);
  };
  const bool SpreadsMask =
      Op.Does == ElementOperation::Signs || Op.Does == ElementOperation::Ones;
  if (elementBytes(Code) >= 4 && !SpreadsMask && !Op.makesMask())
    Apart |= IsPair(A) && IsPair(B) && IsPair(C);
  switch (Op.Does) {
  case ElementOperation::Each:
    if (IsZero(B) && Op.Opcode != NdOp::INT_MULT)
      return A;
    if (IsZero(A) && Op.Opcode == NdOp::INT_ADD && Nodes[B].Size == Size)
      return B;
    Apart |= (A == B && Op.Opcode == NdOp::INT_SUB) || IsZero(A) || IsZero(B);
    break;
  case ElementOperation::Equal:
  case ElementOperation::Greater:
    Apart |= A == B;
    break;
  case ElementOperation::Least:
  case ElementOperation::Greatest:
    if (A == B)
      return A;
    break;
  case ElementOperation::Signs:
  case ElementOperation::Ones:
    break;
  case ElementOperation::Kept:
    if (IsZero(B))
      return B;
    Apart |= isConstant(A);
    break;
  case ElementOperation::Merged:
    if (A == C)
      return A;
    Apart |= isConstant(B);
    break;
  case ElementOperation::Low:
  case ElementOperation::High:
  case ElementOperation::Shuffled:
    // Numbers put together to a vector say more one by one, as a pair two
    // registers were moved to does.
    Apart |= elementBytes(Code) >= 4 && !isVector(A, limits::kMaxVectorDepth) &&
             !(B != NoValue && isVector(B, limits::kMaxVectorDepth));
    break;
  case ElementOperation::Halves:
    Apart |= IsZero(A) || IsZero(B);
    break;
  case ElementOperation::Gathered:
  case ElementOperation::Compared:
  case ElementOperation::Tested:
  case ElementOperation::Repeated:
    if (Apart || (A == B && Op.Does == ElementOperation::Compared)) {
      uint64_t Mask = 0;
      const unsigned Count = Nodes[A].Size / elementBytes(Code);
      for (unsigned K = 0; K != Count; ++K) {
        unsigned Budget = limits::kMaxByteSliceNodes;
        const Value Bit = element(Code, K, A, B, C, Budget);
        if (!isConstant(Bit))
          return make(ValueKind::Operation, NdOp::INTRINSIC, Size,
                      static_cast<uint8_t>(ElementNames | Code), A, B, C);
        Mask |= constantBits(Bit) << K;
      }
      return constant(Mask, Size);
    }
    Apart = false;
    break;
  }
  // The number an element holds where its bit is set is an operand of the
  // operation, as C's function for it takes it.
  if (Op.Does == ElementOperation::Signs)
    B = constant(uint64_t{1} << (elementBytes(Code) * 8 - 1),
                 elementBytes(Code));
  if (!Apart)
    return make(ValueKind::Operation, NdOp::INTRINSIC, Size,
                static_cast<uint8_t>(ElementNames | Code), A, B, C);
  llvm::SmallVector<Value, 64> Parts;
  for (unsigned K = 0; K != Size / elementBytes(Code); ++K) {
    unsigned Budget = limits::kMaxByteSliceNodes;
    Parts.push_back(element(Code, K, A, B, C, Budget));
  }
  for (; Parts.size() > 1; Parts.truncate(Parts.size() / 2))
    for (size_t I = 0; I < Parts.size() / 2; ++I)
      Parts[I] = joined(Parts[2 * I + 1], Parts[2 * I]);
  return Parts.front();
}

Value ValueGraph::lanesOf(Value V) const {
  // The operations were made in the order of their numbers.
  const auto At = llvm::partition_point(
      NamedLanes, [&](const NamedOperation &Made) { return Made.Named < V; });
  assert(At != NamedLanes.end() && At->Named == V && "not a named operation");
  return At->Lanes;
}

Value ValueGraph::joined(Value High, Value Low) {
  const unsigned LowSize = Nodes[Low].Size;
  const unsigned Size = LowSize + Nodes[High].Size;
  if (const Value V = folded(NdOp::CONCAT, Size, High, Low))
    return V;
  // The two halves of one value, in place, are that value, and two slices
  // of it side by side are one slice.
  const ValueNode H = Nodes[High], L = Nodes[Low];
  if (H.Kind == ValueKind::Operation && H.Opcode == NdOp::SUBBYTES &&
      constantBits(H.B) == LowSize && Nodes[H.A].Size == Size &&
      bytes(H.A, 0, LowSize) == Low)
    return H.A;
  if (H.Kind == ValueKind::Operation && H.Opcode == NdOp::SUBBYTES &&
      L.Kind == ValueKind::Operation && L.Opcode == NdOp::SUBBYTES &&
      H.A == L.A && constantBits(H.B) == constantBits(L.B) + LowSize)
    return bytes(H.A, static_cast<unsigned>(constantBits(L.B)), Size);
  if (isWideZero(High))
    return operation(NdOp::INT_ZEXT, Size, Low);
  // The same twice is one number or one vector all over: the shortest that
  // is.
  constexpr unsigned LeastVector = 16;
  if (High == Low && NamesRepeated && Size >= LeastVector &&
      llvm::isPowerOf2_32(Size)) {
    Value One = repeatedIn(Low) != NoValue ? Nodes[Low].A : Low;
    while (isOperation(One, NdOp::CONCAT) && Nodes[One].A == Nodes[One].B)
      One = Nodes[One].A;
    while (isConstant(One) && Nodes[One].Aux == NotAddress &&
           Nodes[One].Size > 1) {
      const unsigned Half = Nodes[One].Size / 2;
      const Value Lower = constant(constantBits(One) & maskOf(Half), Half);
      if (constantBits(One) >> (Half * 8) != constantBits(Lower))
        break;
      One = Lower;
    }
    return make(ValueKind::Operation, NdOp::INTRINSIC, Size,
                static_cast<uint8_t>(ElementNames | kRepeatedElement), One, 0,
                0);
  }
  // A vector whose upper half is zero, of a register's cells.
  if (H.Kind == ValueKind::Operation && H.Opcode == NdOp::INT_ZEXT &&
      LowSize >= 8 && Nodes[H.A].Size == LowSize)
    return operation(NdOp::INT_ZEXT, Size, joined(H.A, Low));
  // The sign of the low half spread over the high half, as cdq makes it,
  // is the low half widened by its sign.
  if (H.Kind == ValueKind::Operation && H.Opcode == NdOp::INT_ASHR &&
      H.A == Low && H.Size == LowSize && isConstant(H.B) &&
      constantBits(H.B) == LowSize * 8 - 1)
    return operation(NdOp::INT_SEXT, Size, Low);
  // Two halves read from memory in one state of it, side by side in the
  // order the machine keeps a value's bytes, are one read of both.
  if (H.Kind == ValueKind::Load && L.Kind == ValueKind::Load &&
      H.Size == L.Size && H.B == L.B && H.Aux == L.Aux && Size <= 8) {
    const ValueNode &First = LittleEndian ? L : H;
    const ValueNode &Second = LittleEndian ? H : L;
    if (operation(NdOp::INT_ADD, AddressBytes, First.A,
                  constant(LowSize, AddressBytes)) == Second.A)
      return load(First.A, H.B, Size, H.Aux);
  }
  return make(ValueKind::Operation, NdOp::CONCAT, Size, 0, High, Low, 0);
}

Value ValueGraph::signJoined(Value Low, Value High) const {
  if (!isOperation(Low, NdOp::INT_ZEXT) || !isOperation(High, NdOp::INT_LEFT))
    return NoValue;
  const Value Part = Nodes[Low].A;
  const unsigned Bytes = Nodes[Part].Size;
  const auto Shifts = [&](Value V, unsigned Bits) {
    return isConstant(Nodes[V].B) && constantBits(Nodes[V].B) == Bits;
  };
  if (Nodes[Low].Size != 2 * Bytes || !Shifts(High, Bytes * 8))
    return NoValue;
  Value Sign = Nodes[High].A;
  if (isOperation(Sign, NdOp::INT_ZEXT) || isOperation(Sign, NdOp::INT_SEXT))
    Sign = Nodes[Sign].A;
  return isOperation(Sign, NdOp::INT_ASHR) && Nodes[Sign].A == Part &&
                 Shifts(Sign, Bytes * 8 - 1)
             ? Part
             : NoValue;
}

bool ValueGraph::isWideZero(Value V) const {
  while (isOperation(V, NdOp::INT_ZEXT) || isOperation(V, NdOp::INT_SEXT) ||
         isOperation(V, NdOp::INT_LEFT))
    V = Nodes[V].A;
  return isConstant(V) && Nodes[V].Aux == NotAddress && constantBits(V) == 0;
}

Value ValueGraph::rejoined(Value Low, Value High) const {
  if (!isOperation(Low, NdOp::INT_ZEXT) || !isOperation(High, NdOp::INT_LEFT))
    return NoValue;
  const Value LowPart = Nodes[Low].A;
  if (!isOperation(LowPart, NdOp::SUBBYTES) ||
      asConstant(Nodes[LowPart].B) != std::optional<uint64_t>(0))
    return NoValue;
  const Value Whole = Nodes[LowPart].A;
  const unsigned LowSize = Nodes[LowPart].Size;
  if (Nodes[Whole].Size != Nodes[Low].Size ||
      asConstant(Nodes[High].B) != std::optional<uint64_t>(LowSize * 8))
    return NoValue;
  Value HighPart = Nodes[High].A;
  if (isOperation(HighPart, NdOp::INT_ZEXT))
    HighPart = Nodes[HighPart].A;
  return isOperation(HighPart, NdOp::SUBBYTES) && Nodes[HighPart].A == Whole &&
                 Nodes[HighPart].Size == Nodes[Whole].Size - LowSize &&
                 asConstant(Nodes[HighPart].B) ==
                     std::optional<uint64_t>(LowSize)
             ? Whole
             : NoValue;
}

Value ValueGraph::assumed(Value V, Value Cond, bool Holds, unsigned &Budget) {
  if (V == Cond)
    return constant(Holds ? 1 : 0, 1);
  if (V == NoValue || Budget == 0 || Nodes[V].Kind != ValueKind::Operation ||
      isNamedOperation(V))
    return V;
  --Budget;
  const ValueNode N = Nodes[V];
  if (N.Opcode == NdOp::SELECT && N.B != NoValue && N.C != NoValue) {
    if (N.A == Cond)
      return assumed(Holds ? N.B : N.C, Cond, Holds, Budget);
    if (isOperation(N.A, NdOp::BOOL_NOT) && Nodes[N.A].A == Cond)
      return assumed(Holds ? N.C : N.B, Cond, Holds, Budget);
  }
  const Value A = assumed(N.A, Cond, Holds, Budget);
  const Value B = assumed(N.B, Cond, Holds, Budget);
  const Value C = assumed(N.C, Cond, Holds, Budget);
  if (A == N.A && B == N.B && C == N.C)
    return V;
  return operation(N.Opcode, N.Size, A, B, C);
}

/// Split a sum of a fixed base and a masked offset. ARM7, for example,
/// takes the bus address from the high bits and the rotate count from the
/// low bits. An unaligned base can carry into the next word. Keep a fixed
/// address only when all selected bits of the sum are known.
static Value maskedSum(ValueGraph &Values, const ValueNode &Sum,
                       uint64_t Select) {
  if (Sum.B == NoValue || Sum.A == NoValue ||
      !Values.isOperation(Sum.A, NdOp::INT_AND))
    return NoValue;
  const auto &Offset = Values.node(Sum.A);
  if (Offset.B == NoValue || Offset.Size != Sum.Size ||
      Values.node(Sum.B).Size != Sum.Size ||
      Values.node(Offset.B).Size != Sum.Size ||
      Values.node(Sum.B).Aux != ValueGraph::NotAddress ||
      Values.node(Offset.B).Aux != ValueGraph::NotAddress)
    return NoValue;
  const auto Base = Values.asConstant(Sum.B);
  const auto Mask = Values.asConstant(Offset.B);
  if (!Base || !Mask)
    return NoValue;
  if (!(*Base & Select) && !(*Mask & ~Select))
    return Sum.A;
  const unsigned Bits = Sum.Size * 8;
  const auto Constant = [&](uint64_t N) {
    return llvm::KnownBits::makeConstant(llvm::APInt(Bits, N));
  };
  llvm::KnownBits Index(Bits);
  Index.Zero = ~llvm::APInt(Bits, *Mask);
  const auto Result =
      llvm::KnownBits::computeForAddSub(
          /*Add=*/true, /*NSW=*/false, /*NUW=*/false, Constant(*Base), Index) &
      Constant(Select);
  return Result.isConstant()
             ? Values.constant(Result.getConstant().getZExtValue(), Sum.Size)
             : NoValue;
}

/// A mask selecting exactly one side of a rotation keeps that shift.
/// In particular, clearing the low word after a swap leaves the original
/// low word shifted up, even if the low word is later written again.
static Value maskedRotation(const ValueGraph &Values, const ValueNode &Pair,
                            uint64_t Mask) {
  Value Left = Pair.A, Right = Pair.B;
  if (Values.isOperation(Right, NdOp::INT_LEFT))
    std::swap(Left, Right);
  if (!Values.isOperation(Left, NdOp::INT_LEFT) ||
      !Values.isOperation(Right, NdOp::INT_RIGHT))
    return NoValue;
  const ValueNode &L = Values.node(Left), &R = Values.node(Right);
  if (L.A != R.A || L.Size != Pair.Size || R.Size != Pair.Size ||
      Values.node(L.A).Size != Pair.Size || L.B == NoValue || R.B == NoValue)
    return NoValue;
  const unsigned Bits = Pair.Size * 8;
  const auto Up = Values.asConstant(L.B);
  if (!Up || *Up == 0 || *Up >= Bits || Values.asConstant(R.B) != Bits - *Up ||
      Values.node(L.B).Aux != ValueGraph::NotAddress ||
      Values.node(R.B).Aux != ValueGraph::NotAddress)
    return NoValue;
  const uint64_t Low = (uint64_t(1) << *Up) - 1;
  if (Mask == Low)
    return Right;
  return Mask == (maskOf(Pair.Size) ^ Low) ? Left : NoValue;
}

/// Whether \p N is zero or one by its operation.
static bool isTruthValue(const ValueNode &N) {
  if (N.Kind == ValueKind::Constant)
    return N.Size == 1 && N.A <= 1 && N.B == 0;
  if (N.Kind != ValueKind::Operation || N.Size != 1)
    return false;
  switch (N.Opcode) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_CARRY:
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR:
  case NdOp::BOOL_NOT:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
  case NdOp::FLOAT_ISNAN:
    return true;
  default:
    return false;
  }
}

bool ValueGraph::isTruth(Value V) const { return isTruthValue(Nodes[V]); }

Value ValueGraph::simplifiedCompare(NdOp Opcode, Value A, Value B) {
  // The sign of a difference against the signed borrow of its operands is
  // their signed order: SF != OF is Left < Right, SF == OF is Right <= Left.
  auto SignedOrder = [&](Value Sign, Value Borrow, Value &Left, Value &Right) {
    const ValueNode S = Nodes[Sign], O = Nodes[Borrow];
    if (S.Kind != ValueKind::Operation || S.Opcode != NdOp::INT_SLESS ||
        O.Kind != ValueKind::Operation || O.Opcode != NdOp::INT_SBOR)
      return false;
    const std::optional<uint64_t> Zero = asConstant(S.B);
    if (!Zero || *Zero != 0 || Nodes[S.B].Aux != NotAddress ||
        Nodes[O.A].Size != Nodes[S.A].Size ||
        Nodes[O.B].Size != Nodes[S.A].Size)
      return false;
    // The sign is that of the borrow's own operands' difference, however
    // the difference came to be written.
    if (operation(NdOp::INT_SUB, Nodes[S.A].Size, O.A, O.B) != S.A)
      return false;
    Left = O.A;
    Right = O.B;
    return true;
  };
  Value Left = NoValue, Right = NoValue;
  const auto Matches = [&](Value X, Value Y) {
    return SignedOrder(X, Y, Left, Right) || SignedOrder(Y, X, Left, Right);
  };
  const auto Order = [&] {
    return Opcode == NdOp::INT_NOTEQUAL
               ? operation(NdOp::INT_SLESS, 1, Left, Right)
               : operation(NdOp::INT_SLESSEQUAL, 1, Right, Left);
  };
  if (Matches(A, B))
    return Order();

  // A conditional compare chooses the sign and overflow together. A
  // fallback bit of 0 gives guard && flag, a 1 gives !guard || flag.
  // Recover the order only when both flags select the same subtraction
  // under the same condition. Their fallback bits need not be equal.
  const auto Guarded = [&](Value V) {
    return (isOperation(V, NdOp::BOOL_AND) || isOperation(V, NdOp::BOOL_OR)) &&
           Nodes[V].Size == 1 && isTruthValue(Nodes[Nodes[V].A]);
  };
  if (!Guarded(A) || !Guarded(B))
    return NoValue;
  const ValueNode X = Nodes[A], Y = Nodes[B];
  if (!Matches(X.B, Y.B))
    return NoValue;
  const auto Guard = [&](const ValueNode &N) {
    return N.Opcode == NdOp::BOOL_AND ? N.A : operation(NdOp::BOOL_NOT, 1, N.A);
  };
  const Value Cond = Guard(X);
  if (Cond != Guard(Y))
    return NoValue;
  const bool Fallback = (Opcode == NdOp::INT_EQUAL) == (X.Opcode == Y.Opcode);
  return operation(NdOp::SELECT, 1, Cond, Order(), constant(Fallback, 1));
}

std::optional<uint64_t> ValueGraph::packedComparisonMask(Value V) const {
  // A compare can set bit zero. Track possible one bits, not just a
  // numerical upper bound: the latter cannot be combined with OR.
  unsigned Remaining = fast::limits::kMaxGuardSteps;
  const auto Visit = [&](const auto &Self, Value Part,
                         unsigned Depth) -> std::optional<uint64_t> {
    if (!Part || !Remaining || Depth > fast::limits::kMaxGuardExpressionDepth)
      return std::nullopt;
    --Remaining;
    const ValueNode &N = Nodes[Part];
    if (N.Kind != ValueKind::Operation || !N.Size || N.Size > 8 || !N.A)
      return std::nullopt;
    if (isTruthValue(N))
      return 1;
    const unsigned Width = N.Size * 8u;
    const uint64_t Mask = llvm::maskTrailingOnes<uint64_t>(Width);
    const auto Of = [&](Value Input) { return Self(Self, Input, Depth + 1); };
    const auto Literal = [&](Value Input) -> std::optional<uint64_t> {
      if (Input && Nodes[Input].Aux == NotAddress)
        return asConstant(Input);
      return std::nullopt;
    };
    switch (N.Opcode) {
    case NdOp::INT_ZEXT:
      return Of(N.A);
    case NdOp::SUBBYTES:
      if (Literal(N.B) == 0)
        if (const auto Bits = Of(N.A))
          return *Bits & Mask;
      break;
    case NdOp::INT_AND:
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
      if (const auto Count = Literal(N.B)) {
        const auto Bits = Of(N.A);
        if (!Bits)
          break;
        if (N.Opcode == NdOp::INT_AND)
          return *Bits & *Count;
        if (*Count < Width)
          return N.Opcode == NdOp::INT_LEFT ? (*Bits << *Count) & Mask
                                            : *Bits >> *Count;
      }
      break;
    case NdOp::INT_OR:
      if (const auto Left = Of(N.A))
        if (const auto Right = Of(N.B))
          return *Left | *Right;
      break;
    case NdOp::SELECT:
      // CINC chooses between a value and that value plus one. Only
      // an empty low bit makes the increment a one-bit insertion.
      for (const auto Arm : {N.B, N.C}) {
        const Value Other = Arm == N.B ? N.C : N.B;
        if (!Arm || !Other || !isOperation(Arm, NdOp::INT_ADD))
          continue;
        const ValueNode &Sum = Nodes[Arm];
        if (Sum.A == Other && Literal(Sum.B) == 1 && Sum.Size == N.Size)
          if (const auto Bits = Of(Other); Bits && !(*Bits & 1))
            return *Bits | 1;
      }
      break;
    default:
      break;
    }
    return std::nullopt;
  };
  return Visit(Visit, V, 0);
}

unsigned ValueGraph::knownTrailingZeros(Value V, unsigned Depth) const {
  const ValueNode &N = Nodes[V];
  const unsigned Width = N.Size * 8u;
  if (N.Kind == ValueKind::Constant) {
    const uint64_t Bits = constantBits(V);
    const unsigned Zeros = Bits ? unsigned(llvm::countr_zero(Bits)) : 64u;
    return std::min(N.Aux == NotAddress
                        ? Zeros
                        : std::min(Zeros, fast::limits::kImageAlignmentBits),
                    Width);
  }
  if (Depth == 0 || N.Kind != ValueKind::Operation)
    return 0;
  const auto Of = [&](Value Operand) {
    return Operand == NoValue ? 0u : knownTrailingZeros(Operand, Depth - 1);
  };
  switch (N.Opcode) {
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
    return std::min(Of(N.A), Of(N.B));
  case NdOp::INT_AND:
    return std::min(std::max(Of(N.A), Of(N.B)), Width);
  case NdOp::INT_MULT:
    return std::min(Of(N.A) + Of(N.B), Width);
  case NdOp::INT_LEFT:
    if (const std::optional<uint64_t> Count = asConstant(N.B);
        Count && *Count < Width)
      return std::min(Of(N.A) + unsigned(*Count), Width);
    return 0;
  case NdOp::INT_ZEXT:
    return Of(N.A) == Nodes[N.A].Size * 8u ? Width : Of(N.A);
  case NdOp::SUBBYTES:
    return asConstant(N.B) == std::optional<uint64_t>(0)
               ? std::min(Of(N.A), Width)
               : 0;
  default:
    return 0;
  }
}

Value ValueGraph::truthBit(Value V, unsigned Bit, unsigned Depth) {
  const ValueNode N = Nodes[V];
  if (Bit >= N.Size * 8u)
    return constant(0, 1);
  if (N.Kind == ValueKind::Constant && N.Aux == NotAddress)
    return constant(Bit < 64 ? (constantBits(V) >> Bit) & 1 : 0, 1);
  if (N.Size == 1 && isTruthValue(N))
    return Bit == 0 ? V : constant(0, 1);
  // Bytes written over part of a value: the bit is of the bytes written
  // where it lies among them, and of the value written over elsewhere.
  if (Depth != 0 && N.Kind == ValueKind::Piece) {
    const unsigned First = N.C * 8u, Width = Nodes[N.B].Size * 8u;
    return Bit >= First && Bit < First + Width
               ? truthBit(N.B, Bit - First, Depth - 1)
               : truthBit(N.A, Bit, Depth - 1);
  }
  if (Depth == 0 || N.Kind != ValueKind::Operation)
    return NoValue;
  const auto Shift = [&]() -> std::optional<uint64_t> {
    return N.B != NoValue ? asConstant(N.B) : std::nullopt;
  };
  switch (N.Opcode) {
  case NdOp::INT_ZEXT:
    return truthBit(N.A, Bit, Depth - 1);
  case NdOp::SUBBYTES: {
    const std::optional<uint64_t> Offset = Shift();
    return Offset && *Offset < 64
               ? truthBit(N.A, Bit + unsigned(*Offset) * 8, Depth - 1)
               : NoValue;
  }
  case NdOp::CONCAT: {
    const unsigned Low = Nodes[N.B].Size * 8u;
    return Bit < Low ? truthBit(N.B, Bit, Depth - 1)
                     : truthBit(N.A, Bit - Low, Depth - 1);
  }
  case NdOp::INT_LEFT: {
    const std::optional<uint64_t> Count = Shift();
    if (!Count)
      return NoValue;
    return Bit < *Count ? constant(0, 1)
                        : truthBit(N.A, Bit - unsigned(*Count), Depth - 1);
  }
  case NdOp::INT_RIGHT: {
    const std::optional<uint64_t> Count = Shift();
    if (!Count)
      return NoValue;
    return *Count >= N.Size * 8u - Bit
               ? constant(0, 1)
               : truthBit(N.A, Bit + unsigned(*Count), Depth - 1);
  }
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR: {
    if (N.B == NoValue)
      return NoValue;
    // A constant, which the graph keeps second, decides its bit or passes
    // the other's on: a one decides an OR whatever the other bit is, a zero
    // an AND, and a one of an XOR negates.
    if (const std::optional<uint64_t> Mask = asConstant(N.B)) {
      const uint64_t Known = Bit < 64 ? (*Mask >> Bit) & 1 : 0;
      if (N.Opcode == NdOp::INT_OR && Known)
        return constant(1, 1);
      if (N.Opcode == NdOp::INT_AND && !Known)
        return constant(0, 1);
      const Value Other = truthBit(N.A, Bit, Depth - 1);
      if (Other == NoValue || N.Opcode != NdOp::INT_XOR || !Known)
        return Other;
      return operation(NdOp::BOOL_NOT, 1, Other);
    }
    const Value Left = truthBit(N.A, Bit, Depth - 1);
    if (Left == NoValue)
      return NoValue;
    const Value Right = truthBit(N.B, Bit, Depth - 1);
    if (Right == NoValue)
      return NoValue;
    return operation(N.Opcode == NdOp::INT_AND  ? NdOp::BOOL_AND
                     : N.Opcode == NdOp::INT_OR ? NdOp::BOOL_OR
                                                : NdOp::BOOL_XOR,
                     1, Left, Right);
  }
  default:
    return NoValue;
  }
}

int ValueGraph::relationMask(Value V, Value &P, Value &Q, unsigned Depth) {
  const ValueNode N = Nodes[V];
  if (N.Kind != ValueKind::Operation || N.Size != 1 || Depth == 0)
    return -1;
  // A comparison of the pair, which is taken in the order of its values.
  const auto Pair = [&](Value X, Value Y) {
    if (X == Y || X == NoValue || Y == NoValue ||
        Nodes[X].Size != Nodes[Y].Size)
      return false;
    const Value Low = std::min(X, Y), High = std::max(X, Y);
    if (P == NoValue) {
      P = Low;
      Q = High;
    }
    return P == Low && Q == High;
  };
  switch (N.Opcode) {
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL: {
    if (!Pair(N.A, N.B))
      return -1;
    const bool Forward = N.A == P;
    switch (N.Opcode) {
    case NdOp::FLOAT_LESS:
      return Forward ? RelationLess : RelationGreater;
    case NdOp::FLOAT_LESSEQUAL:
      return RelationEqual | (Forward ? RelationLess : RelationGreater);
    case NdOp::FLOAT_EQUAL:
      return RelationEqual;
    default:
      return RelationAll & ~RelationEqual;
    }
  }
  case NdOp::BOOL_NOT: {
    const int Inner = relationMask(N.A, P, Q, Depth - 1);
    return Inner < 0 ? -1 : RelationAll & ~Inner;
  }
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR: {
    if (N.B == NoValue)
      return -1;
    // Either value a NaN: the pair is unordered.
    if (N.Opcode == NdOp::BOOL_OR && isOperation(N.A, NdOp::FLOAT_ISNAN) &&
        isOperation(N.B, NdOp::FLOAT_ISNAN))
      return Pair(Nodes[N.A].A, Nodes[N.B].A) ? RelationUnordered : -1;
    const int Left = relationMask(N.A, P, Q, Depth - 1);
    if (Left < 0)
      return -1;
    const int Right = relationMask(N.B, P, Q, Depth - 1);
    if (Right < 0)
      return -1;
    return N.Opcode == NdOp::BOOL_AND  ? Left & Right
           : N.Opcode == NdOp::BOOL_OR ? Left | Right
                                       : Left ^ Right;
  }
  default:
    return -1;
  }
}

Value ValueGraph::relation(int Mask, Value P, Value Q) {
  // Made directly: each form is the one this would give for itself.
  const auto Op = [&](NdOp Opcode, Value A, Value B = NoValue) {
    return make(ValueKind::Operation, Opcode, 1, 0, A, B, NoValue);
  };
  const auto Not = [&](Value A) { return Op(NdOp::BOOL_NOT, A); };
  const auto Unordered = [&]() {
    return Op(NdOp::BOOL_OR, Op(NdOp::FLOAT_ISNAN, P),
              Op(NdOp::FLOAT_ISNAN, Q));
  };
  const auto LessOrGreater = [&]() {
    return Op(NdOp::BOOL_OR, Op(NdOp::FLOAT_LESS, P, Q),
              Op(NdOp::FLOAT_LESS, Q, P));
  };
  switch (Mask) {
  case 0:
    return constant(0, 1);
  case RelationAll:
    return constant(1, 1);
  case RelationLess:
    return Op(NdOp::FLOAT_LESS, P, Q);
  case RelationGreater:
    return Op(NdOp::FLOAT_LESS, Q, P);
  case RelationEqual:
    return Op(NdOp::FLOAT_EQUAL, P, Q);
  case RelationLess | RelationEqual:
    return Op(NdOp::FLOAT_LESSEQUAL, P, Q);
  case RelationGreater | RelationEqual:
    return Op(NdOp::FLOAT_LESSEQUAL, Q, P);
  case RelationAll & ~RelationEqual:
    return Op(NdOp::FLOAT_NOTEQUAL, P, Q);
  case RelationUnordered:
    return Unordered();
  case RelationLess | RelationGreater:
    return LessOrGreater();
  case RelationAll & ~RelationLess:
    return Not(Op(NdOp::FLOAT_LESS, P, Q));
  case RelationAll & ~RelationGreater:
    return Not(Op(NdOp::FLOAT_LESS, Q, P));
  case RelationAll & ~(RelationLess | RelationEqual):
    return Not(Op(NdOp::FLOAT_LESSEQUAL, P, Q));
  case RelationAll & ~(RelationGreater | RelationEqual):
    return Not(Op(NdOp::FLOAT_LESSEQUAL, Q, P));
  case RelationAll & ~RelationUnordered:
    return Not(Unordered());
  default: // Equal or unordered.
    return Not(LessOrGreater());
  }
}

Value ValueGraph::simplifiedBool(NdOp Opcode, Value A, Value B) {
  // An order with equality added or removed: for the unsigned and the signed
  // comparison alike, (x < y || x == y) is x <= y, and (y <= x && x != y) is
  // y < x.
  auto Match = [&](Value Order, Value Equality) -> Value {
    const ValueNode O = Nodes[Order], E = Nodes[Equality];
    if (O.Kind != ValueKind::Operation || E.Kind != ValueKind::Operation ||
        (E.Opcode != NdOp::INT_EQUAL && E.Opcode != NdOp::INT_NOTEQUAL))
      return NoValue;
    bool SameOperands =
        (O.A == E.A && O.B == E.B) || (O.A == E.B && O.B == E.A);
    const unsigned Width = Nodes[O.A].Size;
    if (!SameOperands && Width <= 8 && Nodes[O.B].Size == Width &&
        Nodes[E.A].Size == Width && Nodes[E.B].Size == Width) {
      // The equality may compare other operands with the same difference:
      // x + 16 == 9 is written x == -7.
      const Value Order1 = operation(NdOp::INT_SUB, Width, O.A, O.B);
      const Value Order2 = operation(NdOp::INT_SUB, Width, O.B, O.A);
      const Value Equal1 = operation(NdOp::INT_SUB, Width, E.A, E.B);
      const Value Equal2 = operation(NdOp::INT_SUB, Width, E.B, E.A);
      SameOperands = Order1 == Equal1 || Order1 == Equal2 || Order2 == Equal1 ||
                     Order2 == Equal2;
    }
    if (!SameOperands)
      return NoValue;
    if (Opcode == NdOp::BOOL_OR && E.Opcode == NdOp::INT_EQUAL) {
      if (O.Opcode == NdOp::INT_LESS)
        return operation(NdOp::INT_LESSEQUAL, 1, O.A, O.B);
      if (O.Opcode == NdOp::INT_SLESS)
        return operation(NdOp::INT_SLESSEQUAL, 1, O.A, O.B);
    }
    if (Opcode == NdOp::BOOL_AND && E.Opcode == NdOp::INT_NOTEQUAL) {
      if (O.Opcode == NdOp::INT_LESSEQUAL)
        return operation(NdOp::INT_LESS, 1, O.A, O.B);
      if (O.Opcode == NdOp::INT_SLESSEQUAL)
        return operation(NdOp::INT_SLESS, 1, O.A, O.B);
    }
    return NoValue;
  };
  if (const Value V = Match(A, B))
    return V;
  return Match(B, A);
}

Value ValueGraph::simplify(NdOp Opcode, unsigned Size, Value A, Value B,
                           Value C) {
  const auto Generic = [&] {
    return make(ValueKind::Operation, Opcode, Size, 0, A, B, C);
  };
  if (A == NoValue)
    return Generic();
  const unsigned ASize = Nodes[A].Size;
  // A copy to fewer bytes keeps the low ones, one to more adds zeros.
  if (Opcode == NdOp::COPY)
    return Size < ASize ? bytes(A, 0, Size) : zeroExtended(A, Size);
  const std::optional<uint64_t> KA = asConstant(A);
  const std::optional<uint64_t> KB =
      B == NoValue ? std::nullopt : asConstant(B);
  const uint64_t Ones = maskOf(Size);

  switch (Opcode) {
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL:
    if (B == NoValue)
      break;
    // Two values widened from one format compare as they do: widening
    // keeps every value of it.
    if (isOperation(A, NdOp::FLOAT_FLOAT2FLOAT) &&
        isOperation(B, NdOp::FLOAT_FLOAT2FLOAT)) {
      const Value X = Nodes[A].A, Y = Nodes[B].A;
      if (X != NoValue && Y != NoValue && Nodes[X].Size == Nodes[Y].Size &&
          Nodes[X].Size < ASize)
        return operation(Opcode, Size, X, Y);
    }
    // Equality and inequality do not care which value comes first: the
    // lower one does, so that both spellings are one value.
    if ((Opcode == NdOp::FLOAT_EQUAL || Opcode == NdOp::FLOAT_NOTEQUAL) &&
        B < A)
      return operation(Opcode, Size, B, A);
    break;
  case NdOp::FLOAT_ISNAN:
    if (isOperation(A, NdOp::FLOAT_FLOAT2FLOAT) && Nodes[A].A != NoValue &&
        Nodes[Nodes[A].A].Size < ASize)
      return operation(Opcode, Size, Nodes[A].A);
    break;
  case NdOp::FLOAT_INT2FLOAT:
  case NdOp::FLOAT_FLOAT2FLOAT:
    // Widening keeps every value, so narrowing back gives what was widened.
    if (Opcode == NdOp::FLOAT_FLOAT2FLOAT && Size < ASize &&
        isOperation(A, NdOp::FLOAT_FLOAT2FLOAT) && Nodes[A].A != NoValue &&
        Nodes[Nodes[A].A].Size == Size)
      return Nodes[A].A;
    if (KA && Nodes[A].Aux == NotAddress)
      if (const std::optional<uint64_t> Bits =
              exactConversion(Opcode, *KA, ASize, Size))
        return constant(*Bits, Size);
    break;

  case NdOp::CONCAT:
    if (B != NoValue && ASize + Nodes[B].Size == Size)
      return joined(A, B);
    break;

  case NdOp::INT_ADD:
    if (B == NoValue || ASize != Size || Nodes[B].Size != Size)
      break;
    if (KA && !KB)
      return operation(Opcode, Size, B, A);
    if (KB) {
      if (*KB == 0)
        return A;
      if (KA)
        break;
      const ValueNode N = Nodes[A];
      if (N.Kind == ValueKind::Stack && Size == N.Size)
        return stack(stackOffset(A) + signedConstant(B), Size, N.C);
      if (StackWindowBytes)
        if (const Value Frame = intoStackWindow(N, Size, *KB); Frame != NoValue)
          return Frame;
      if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ADD &&
          isConstant(N.B) && Size <= 8)
        if (const uint8_t Kind = addressSum(Nodes[N.B].Aux, Nodes[B].Aux);
            Kind != NoAddressKind)
          return operation(Opcode, Size, N.A,
                           constant(constantBits(N.B) + *KB, Size, Kind));
    }
    break;

  case NdOp::INT_SUB:
    if (B == NoValue || ASize != Size || Nodes[B].Size != Size)
      break;
    if (A == B && Size <= 8)
      return constant(0, Size);
    if (KB && Size <= 8)
      return operation(
          NdOp::INT_ADD, Size, A,
          constant(uint64_t{0} - *KB, Size, addressNegated(Nodes[B].Aux)));
    // Two stack addresses made after the same calls of unknown effect lie
    // a known distance apart.
    if (isStackRelative(A) && isStackRelative(B) && Size == Nodes[A].Size &&
        Nodes[A].C == Nodes[B].C)
      return constant(
          static_cast<uint64_t>(stackOffset(A) - stackOffset(B)) & Ones, Size);
    break;

  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_XOR:
    if (B == NoValue || ASize != Size || Nodes[B].Size != Size)
      break;
    // A value combined with itself, at any width.
    if (A == B)
      return Opcode == NdOp::INT_XOR ? constant(0, Size) : A;
    // The dividend of a division: the high half is the sign of the low one,
    // as cdq and cqo make it, or zero.
    if (Opcode == NdOp::INT_OR && !KA && !KB) {
      Value Part = signJoined(B, A);
      if (Part == NoValue)
        Part = signJoined(A, B);
      if (Part != NoValue)
        return operation(NdOp::INT_SEXT, Size, Part);
      if (Size > 8 && isWideZero(A))
        return B;
      if (Size > 8 && isWideZero(B))
        return A;
    }
    if (Size > 8)
      break;
    if (KA && !KB)
      return operation(Opcode, Size, B, A);
    if (Opcode == NdOp::INT_OR && !KA && !KB) {
      if (const Value Whole = rejoined(A, B); Whole != NoValue)
        return Whole;
      if (const Value Whole = rejoined(B, A); Whole != NoValue)
        return Whole;
    }
    // Truth values, or truth values widened alike, combine as truth values.
    if (!KA && !KB) {
      const NdOp Logical = Opcode == NdOp::INT_AND  ? NdOp::BOOL_AND
                           : Opcode == NdOp::INT_OR ? NdOp::BOOL_OR
                                                    : NdOp::BOOL_XOR;
      const auto Truth = [&](Value V) -> Value {
        if (Size == 1)
          return isTruthValue(Nodes[V]) ? V : NoValue;
        const ValueNode &N = Nodes[V];
        return N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT &&
                       Nodes[N.A].Size == 1 && isTruthValue(Nodes[N.A])
                   ? N.A
                   : NoValue;
      };
      const Value TruthA = Truth(A), TruthB = Truth(B);
      if (TruthA != NoValue && TruthB != NoValue) {
        const Value Both = operation(Logical, 1, TruthA, TruthB);
        return Size == 1 ? Both : zeroExtended(Both, Size);
      }
    }
    if (KB && !KA) {
      if (*KB == 0)
        return Opcode == NdOp::INT_AND ? B : A;
      // A choice between two numbers, combined with a third, is a choice
      // between the two combinations: a comparison's mask anded with one
      // is the comparison.
      if (isOperation(A, NdOp::SELECT) && Nodes[A].B != NoValue &&
          Nodes[A].C != NoValue && Nodes[B].Aux == NotAddress)
        if (const std::optional<uint64_t> Then = asConstant(Nodes[A].B),
            Else = asConstant(Nodes[A].C);
            Then && Else && Nodes[Nodes[A].B].Aux == NotAddress &&
            Nodes[Nodes[A].C].Aux == NotAddress) {
          const auto Combine = [&](uint64_t X) {
            return Opcode == NdOp::INT_AND  ? X & *KB
                   : Opcode == NdOp::INT_OR ? X | *KB
                                            : X ^ *KB;
          };
          return operation(NdOp::SELECT, Size, Nodes[A].A,
                           constant(Combine(*Then) & Ones, Size),
                           constant(Combine(*Else) & Ones, Size));
        }
      if (Opcode == NdOp::INT_AND && Nodes[B].Aux == NotAddress &&
          ASize == Size && isOperation(A, NdOp::INT_ADD))
        if (const Value Part = maskedSum(*this, Nodes[A], *KB); Part != NoValue)
          return Part;
      // Two numbers of one operation make one: x & c & d is x & (c & d).
      if (isOperation(A, Opcode) && Nodes[A].B != NoValue &&
          Nodes[B].Aux == NotAddress)
        if (const std::optional<uint64_t> Inner = asConstant(Nodes[A].B);
            Inner && Nodes[Nodes[A].B].Aux == NotAddress) {
          const uint64_t Merged = Opcode == NdOp::INT_AND  ? *Inner & *KB
                                  : Opcode == NdOp::INT_OR ? *Inner | *KB
                                                           : *Inner ^ *KB;
          return operation(Opcode, Size, Nodes[A].A, constant(Merged, Size));
        }
      // The lowest bit of a word made of truth values, as machines take
      // one flag out of a word of them, is that flag.
      if (Opcode == NdOp::INT_AND && *KB == 1)
        if (const Value Bit = truthBit(A, 0, limits::kMaxTruthBitDepth);
            Bit != NoValue)
          return zeroExtended(Bit, Size);
      if (*KB == Ones && Opcode != NdOp::INT_XOR)
        return Opcode == NdOp::INT_AND ? A : B;
      if (Opcode == NdOp::INT_AND && Nodes[B].Aux == NotAddress &&
          isOperation(A, NdOp::INT_OR))
        if (const Value Shift = maskedRotation(*this, Nodes[A], *KB);
            Shift != NoValue)
          return Shift;
      // A mask that keeps nothing above the part of a register written last
      // masks that part, or what is computed from it: what the register held
      // above it does not count.
      if (Opcode == NdOp::INT_AND && Nodes[B].Aux == NotAddress)
        if (const unsigned Bytes =
                llvm::bit_ceil(unsigned(llvm::bit_width(*KB) + 7) / 8);
            Bytes < Size &&
            !(isOperation(A, NdOp::INT_ZEXT) &&
              Nodes[Nodes[A].A].Size <= Bytes) &&
            readsLowWritten(A, Bytes, fast::limits::kMaxLowWrittenDepth))
          return operation(Opcode, Size, zeroExtended(bytes(A, 0, Bytes), Size),
                           B);
      // A mask that keeps every bit a zero-extended value can have set
      // keeps the value; one that keeps exactly the bits of a value widened
      // with its sign makes it the value widened with zeros.
      if (Opcode == NdOp::INT_AND && isOperation(A, NdOp::INT_ZEXT)) {
        const Value Widened = Nodes[A].A;
        uint64_t Inner = maskOf(Nodes[Widened].Size);
        if (isOperation(Widened, NdOp::INT_AND))
          Inner = asConstant(Nodes[Widened].B).value_or(Inner);
        if ((*KB & Inner) == Inner)
          return A;
      }
      if (Opcode == NdOp::INT_AND && isOperation(A, NdOp::INT_SEXT) &&
          *KB == maskOf(Nodes[Nodes[A].A].Size))
        return zeroExtended(Nodes[A].A, Size);
    }
    break;

  case NdOp::SELECT:
    // One of two equal values is that value; one or zero by a truth value
    // is the truth value, or its negation, widened.
    if (B != NoValue && B == C)
      return B;
    // By a constant it is the one the constant picks.
    if (KA && B != NoValue && C != NoValue && Nodes[B].Size == Size &&
        Nodes[C].Size == Size)
      return *KA ? B : C;
    // By a truth value negated it is the other choice by the truth value.
    if (B != NoValue && C != NoValue && ASize == 1 &&
        isOperation(A, NdOp::BOOL_NOT) && isTruthValue(Nodes[Nodes[A].A]))
      return operation(NdOp::SELECT, Size, Nodes[A].A, C, B);
    // The remainder of a signed division by a power of two, as code makes
    // it without dividing: the low bits of the number where its negation
    // is negative, and otherwise the low bits of the negation, negated.
    // The most negative number, whose negation is itself, has no low bits
    // either way. The divisor is a positive number of the width: the sign
    // bit is none.
    if (B != NoValue && C != NoValue && ASize == 1 && Size <= 8 &&
        Nodes[A].Kind == ValueKind::Operation) {
      const auto Negated = [&](Value V) {
        const ValueNode &N = Nodes[V];
        if (N.Kind != ValueKind::Operation)
          return NoValue;
        if (N.Opcode == NdOp::INT_NEG2)
          return N.A;
        if (N.Opcode == NdOp::INT_SUB && N.B != NoValue &&
            asConstant(N.A) == std::optional<uint64_t>(0) &&
            Nodes[N.A].Aux == NotAddress)
          return N.B;
        return NoValue;
      };
      const auto LowBits = [&](Value V, uint64_t &Mask) {
        if (!isOperation(V, NdOp::INT_AND) || Nodes[V].B == NoValue)
          return NoValue;
        const std::optional<uint64_t> K = asConstant(Nodes[V].B);
        if (!K || Nodes[Nodes[V].B].Aux != NotAddress)
          return NoValue;
        Mask = *K;
        return Nodes[V].A;
      };
      const auto Remainder = [&](Value OfNegation, Value OfNumber,
                                 Value Negation) {
        uint64_t Mask = 0, Other = 0;
        const Value Number = LowBits(OfNumber, Mask);
        const Value Inner = Negated(OfNegation);
        if (Number == NoValue || Inner == NoValue ||
            LowBits(Inner, Other) != Negation || Mask != Other || Mask == 0 ||
            !llvm::isPowerOf2_64(Mask + 1) ||
            Mask + 1 >= uint64_t(1) << (Size * 8 - 1) ||
            Negated(Negation) != Number || Nodes[Number].Size != Size)
          return NoValue;
        return operation(NdOp::INT_SREM, Size, Number,
                         constant(Mask + 1, Size));
      };
      const ValueNode &Test = Nodes[A];
      Value Whole = NoValue;
      if (Test.Opcode == NdOp::INT_SLESS && Test.B != NoValue &&
          asConstant(Test.B) == std::optional<uint64_t>(0) &&
          Nodes[Test.A].Size == Size)
        Whole = Remainder(C, B, Test.A);
      else if (Test.Opcode == NdOp::INT_SLESSEQUAL && Test.B != NoValue &&
               asConstant(Test.A) == std::optional<uint64_t>(0) &&
               Nodes[Test.B].Size == Size)
        Whole = Remainder(B, C, Test.B);
      if (Whole != NoValue)
        return Whole;
    }
    // A choice inside it by the same condition is made the same way; one
    // by the condition's negation, the other way.
    if (B != NoValue && C != NoValue) {
      const auto Negates = [&](Value Other) {
        return ASize == 1 && Nodes[Other].Size == 1 && isTruthValue(Nodes[A]) &&
               isTruthValue(Nodes[Other]) &&
               operation(NdOp::BOOL_NOT, 1, A) == Other;
      };
      if (isOperation(B, NdOp::SELECT) && Nodes[B].B != NoValue &&
          Nodes[B].C != NoValue) {
        if (Nodes[B].A == A)
          return operation(NdOp::SELECT, Size, A, Nodes[B].B, C);
        if (Negates(Nodes[B].A))
          return operation(NdOp::SELECT, Size, A, Nodes[B].C, C);
      }
      if (isOperation(C, NdOp::SELECT) && Nodes[C].B != NoValue &&
          Nodes[C].C != NoValue) {
        if (Nodes[C].A == A)
          return operation(NdOp::SELECT, Size, A, B, Nodes[C].C);
        if (Negates(Nodes[C].A))
          return operation(NdOp::SELECT, Size, A, B, Nodes[C].B);
      }
    }
    // So deeper in each choice, where code that runs instructions under one
    // condition, as ARM's does, chooses again by it in what each of them
    // makes: the condition holds as that choice says.
    if (!Assuming && B != NoValue && C != NoValue && ASize == 1 &&
        isTruthValue(Nodes[A])) {
      Assuming = true;
      unsigned Budget = fast::limits::kMaxAssumedOperations;
      const Value Then = assumed(B, A, true, Budget);
      Budget = fast::limits::kMaxAssumedOperations;
      const Value Else = assumed(C, A, false, Budget);
      Assuming = false;
      if (Then != B || Else != C)
        return operation(NdOp::SELECT, Size, A, Then, Else);
    }
    // A choice between a truth value and zero or one by a truth value is
    // the two combined: c ? t : 0 is c && t, c ? 1 : t is c || t, and so
    // with the other order for the condition's negation.
    if (B != NoValue && C != NoValue && Size <= 8 && ASize == 1 &&
        isTruthValue(Nodes[A]) && Nodes[B].Size == Size &&
        Nodes[C].Size == Size) {
      const auto Truth = [&](Value V) -> Value {
        const ValueNode &N = Nodes[V];
        if (N.Size == 1 && isTruthValue(N) && N.Kind == ValueKind::Operation)
          return V;
        return N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT &&
                       Nodes[N.A].Size == 1 && isTruthValue(Nodes[N.A])
                   ? N.A
                   : NoValue;
      };
      const std::optional<uint64_t> Then = asConstant(B), Else = asConstant(C);
      const Value TruthThen = Then ? NoValue : Truth(B);
      const Value TruthElse = Else ? NoValue : Truth(C);
      Value Both = NoValue;
      if (Else && *Else <= 1 && TruthThen != NoValue)
        Both = *Else ? operation(NdOp::BOOL_OR, 1,
                                 operation(NdOp::BOOL_NOT, 1, A), TruthThen)
                     : operation(NdOp::BOOL_AND, 1, A, TruthThen);
      else if (Then && *Then <= 1 && TruthElse != NoValue)
        Both = *Then ? operation(NdOp::BOOL_OR, 1, A, TruthElse)
                     : operation(NdOp::BOOL_AND, 1,
                                 operation(NdOp::BOOL_NOT, 1, A), TruthElse);
      if (Both != NoValue)
        return zeroExtended(Both, Size);
    }
    if (B != NoValue && C != NoValue && Size <= 8 && ASize == 1 &&
        isTruthValue(Nodes[A])) {
      const std::optional<uint64_t> Then = asConstant(B), Else = asConstant(C);
      if (Then && Else && *Then == 1 && *Else == 0)
        return zeroExtended(A, Size);
      if (Then && Else && *Then == 0 && *Else == 1)
        return zeroExtended(operation(NdOp::BOOL_NOT, 1, A), Size);
    }
    break;

  case NdOp::INT_MULT:
    if (B == NoValue || ASize != Size || Nodes[B].Size != Size || Size > 8)
      break;
    if (KA && !KB)
      return operation(Opcode, Size, B, A);
    if (KB && !KA) {
      if (*KB == 1)
        return A;
      if (*KB == 0)
        return B;
    }
    break;

  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
    if (KB && *KB == 0 && ASize == Size)
      return A;
    // A value shifted up by whole bytes and back down by as many is its
    // low bytes widened: with zeros by a logical shift, with the sign by
    // an arithmetic one. Machines without an instruction that widens
    // write the pair.
    if (Opcode != NdOp::INT_LEFT && KB && ASize == Size && Size <= 8 &&
        *KB % 8 == 0 && *KB != 0 && *KB < Size * 8 &&
        isOperation(A, NdOp::INT_LEFT) && Nodes[A].Size == Size &&
        asConstant(Nodes[A].B) == KB) {
      const Value Low = bytes(Nodes[A].A, 0, Size - unsigned(*KB / 8));
      return operation(Opcode == NdOp::INT_RIGHT ? NdOp::INT_ZEXT
                                                 : NdOp::INT_SEXT,
                       Size, Low);
    }
    break;

  case NdOp::INT_ZEXT:
    if (ASize == Size)
      return A;
    if (ASize > Size)
      break;
    if (isOperation(A, NdOp::INT_ZEXT))
      return operation(Opcode, Size, Nodes[A].A);
    break;

  case NdOp::INT_SEXT:
    if (ASize == Size)
      return A;
    if (ASize > Size)
      break;
    if (isOperation(A, NdOp::INT_SEXT))
      return operation(Opcode, Size, Nodes[A].A);
    // A zero-extended value has a clear sign bit.
    if (isOperation(A, NdOp::INT_ZEXT))
      return operation(NdOp::INT_ZEXT, Size, Nodes[A].A);
    break;

  case NdOp::SUBBYTES:
    if (KB && *KB + Size <= ASize)
      return bytes(A, static_cast<unsigned>(*KB), Size);
    break;

  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL: {
    if (B == NoValue || ASize != Nodes[B].Size || Size != 1)
      break;
    const bool Equal = Opcode == NdOp::INT_EQUAL;
    if (KA && !KB)
      return operation(Opcode, Size, B, A);
    if (A == B)
      return constant(Equal ? 1 : 0, 1);
    // The bits a mask keeps of a word of truth values against a constant:
    // equal where each kept bit is as the constant has it.
    if (KB && !KA && isOperation(A, NdOp::INT_AND) && ASize <= 8)
      if (const std::optional<uint64_t> Mask = asConstant(Nodes[A].B);
          Mask && *Mask &&
          llvm::popcount(*Mask) <= int(limits::kMaxTruthBits)) {
        if (*KB & ~*Mask)
          return constant(Equal ? 0 : 1, 1);
        Value All = constant(1, 1);
        bool Known = true;
        for (unsigned Bit = 0; Bit < ASize * 8u && Known; ++Bit) {
          if (!((*Mask >> Bit) & 1))
            continue;
          Value Truth = truthBit(Nodes[A].A, Bit, limits::kMaxTruthBitDepth);
          if (Truth == NoValue) {
            Known = false;
            break;
          }
          if (!((*KB >> Bit) & 1))
            Truth = operation(NdOp::BOOL_NOT, 1, Truth);
          All = operation(NdOp::BOOL_AND, 1, All, Truth);
        }
        if (Known)
          return Equal ? All : operation(NdOp::BOOL_NOT, 1, All);
      }
    // Two truth values made of floating comparisons of one pair: equal for
    // the outcomes both or neither hold for.
    if (!KA && !KB && ASize == 1) {
      Value P = NoValue, Q = NoValue;
      const int Left = relationMask(A, P, Q, limits::kMaxRelationDepth);
      const int Right =
          Left < 0 ? -1 : relationMask(B, P, Q, limits::kMaxRelationDepth);
      if (Right >= 0)
        return relation(Equal ? 15 & ~(Left ^ Right) : Left ^ Right, P, Q);
    }
    if (KB && !KA) {
      const ValueNode N = Nodes[A];
      if (*KB == 0) {
        Value Left = NoValue, Right = NoValue;
        if (asDifference(A, Left, Right) ||
            (N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_XOR &&
             ((Left = N.A), (Right = N.B), true)))
          return operation(Opcode, 1, Left, Right);
      }
      if (isTruthValue(N) && *KB <= 1) {
        // A truth value against zero or one is itself or its negation.
        const bool Same = (*KB == 1) == Equal;
        return Same ? A : operation(NdOp::BOOL_NOT, 1, A);
      }
      // So is one that was widened first.
      if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT &&
          Nodes[N.A].Size == 1 && isTruthValue(Nodes[N.A]) && *KB <= 1) {
        const bool Same = (*KB == 1) == Equal;
        return Same ? N.A : operation(NdOp::BOOL_NOT, 1, N.A);
      }
    }
    if (!KA && !KB)
      if (const Value V = simplifiedCompare(Opcode, A, B))
        return V;
    break;
  }

  case NdOp::INT_LESS:
    // Nothing is below zero; a truth value is below one where it is false
    // and above zero where it is true.
    if (KB && *KB == 0 && Size == 1)
      return constant(0, 1);
    if (KB && !KA && *KB == 1 && Size == 1) {
      const ValueNode &N = Nodes[A];
      const Value Truth =
          ASize == 1 && isTruthValue(N) ? A
          : N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT &&
                  Nodes[N.A].Size == 1 && isTruthValue(Nodes[N.A])
              ? N.A
              : NoValue;
      if (Truth != NoValue)
        return operation(NdOp::BOOL_NOT, 1, Truth);
    }
    if (KA && !KB && *KA == 0 && Size == 1 && B != NoValue) {
      const ValueNode &N = Nodes[B];
      if (Nodes[B].Size == 1 && isTruthValue(N))
        return B;
      if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT &&
          Nodes[N.A].Size == 1 && isTruthValue(Nodes[N.A]))
        return N.A;
    }
    if (A == B && Size == 1)
      return constant(0, 1);
    break;
  case NdOp::INT_SLESS:
    if (A == B && Size == 1)
      return constant(0, 1);
    break;
  case NdOp::INT_LESSEQUAL:
    if (KA && *KA == 0 && Size == 1)
      return constant(1, 1);
    if (A == B && Size == 1)
      return constant(1, 1);
    break;
  case NdOp::INT_SLESSEQUAL:
    if (A == B && Size == 1)
      return constant(1, 1);
    break;

  case NdOp::INT_CARRY:
    // At width W, adding a nonzero immediate K carries precisely from
    // 2^W - K onwards. An image address is not a fixed threshold.
    if (Size == 1 && B && ASize == Nodes[B].Size && ASize <= 8 &&
        KA.has_value() != KB.has_value()) {
      const Value K = KA ? A : B;
      if (Nodes[K].Aux != NotAddress)
        break;
      if (uint64_t Bits = constantBits(K))
        return operation(NdOp::INT_LESSEQUAL, 1, constant(-Bits, ASize),
                         KA ? B : A);
      return constant(0, 1);
    }
    [[fallthrough]];
  case NdOp::INT_SOVF:
  case NdOp::INT_SBOR:
    // Adding or subtracting zero neither carries nor overflows.
    if (KB && *KB == 0 && Size == 1 && Nodes[B].Aux == NotAddress)
      return constant(0, 1);
    break;

  case NdOp::BOOL_NOT: {
    if (Size != 1 || ASize != 1)
      break;
    // Of floating comparisons of one pair: the outcomes they leave out.
    {
      Value P = NoValue, Q = NoValue;
      const int Mask = relationMask(A, P, Q, limits::kMaxRelationDepth);
      if (Mask >= 0)
        return relation(15 & ~Mask, P, Q);
    }
    const ValueNode N = Nodes[A];
    if (N.Kind != ValueKind::Operation)
      break;
    switch (N.Opcode) {
    case NdOp::BOOL_NOT:
      if (isTruthValue(Nodes[N.A]))
        return N.A;
      break;
    case NdOp::INT_EQUAL:
      return operation(NdOp::INT_NOTEQUAL, 1, N.A, N.B);
    case NdOp::INT_NOTEQUAL:
      return operation(NdOp::INT_EQUAL, 1, N.A, N.B);
    case NdOp::INT_LESS:
      return operation(NdOp::INT_LESSEQUAL, 1, N.B, N.A);
    case NdOp::INT_LESSEQUAL:
      return operation(NdOp::INT_LESS, 1, N.B, N.A);
    case NdOp::INT_SLESS:
      return operation(NdOp::INT_SLESSEQUAL, 1, N.B, N.A);
    case NdOp::INT_SLESSEQUAL:
      return operation(NdOp::INT_SLESS, 1, N.B, N.A);
    default:
      break;
    }
    break;
  }

  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR:
  case NdOp::BOOL_XOR: {
    if (B == NoValue || Size != 1 || ASize != 1 || Nodes[B].Size != 1)
      break;
    if (KA && !KB)
      return operation(Opcode, Size, B, A);
    // Floating comparisons of one pair combine as the outcomes they hold
    // for.
    if (!KA && !KB) {
      Value P = NoValue, Q = NoValue;
      const int Left = relationMask(A, P, Q, limits::kMaxRelationDepth);
      const int Right =
          Left < 0 ? -1 : relationMask(B, P, Q, limits::kMaxRelationDepth);
      if (Right >= 0)
        return relation(Opcode == NdOp::BOOL_AND  ? Left & Right
                        : Opcode == NdOp::BOOL_OR ? Left | Right
                                                  : Left ^ Right,
                        P, Q);
    }
    const bool TruthA = isTruthValue(Nodes[A]), TruthB = isTruthValue(Nodes[B]);
    if (KB && !KA && *KB <= 1 && TruthA) {
      if (Opcode == NdOp::BOOL_AND)
        return *KB ? A : B;
      if (Opcode == NdOp::BOOL_OR)
        return *KB ? B : A;
      return *KB ? operation(NdOp::BOOL_NOT, 1, A) : A;
    }
    if (TruthA && TruthB && !KA && !KB) {
      if (Opcode == NdOp::BOOL_XOR) {
        if (const Value V = simplifiedCompare(NdOp::INT_NOTEQUAL, A, B))
          return V;
      } else {
        if (A == B)
          return A;
        if (const Value V = simplifiedBool(Opcode, A, B))
          return V;
      }
    }
    break;
  }

  default:
    break;
  }

  if (KA && (B == NoValue || KB) && C == NoValue)
    if (const Value V = folded(Opcode, Size, A, B))
      return V;
  return Generic();
}
