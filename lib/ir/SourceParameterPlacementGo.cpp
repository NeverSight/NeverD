//===- SourceParameterPlacementGo.cpp - Go's internal register ABI --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Go's internal register ABI (abi-internal.md, "Function call argument and
/// result passing"), which the Go compiler builds code for on x86-64 and
/// AArch64: each argument's scalars take the next integer and floating
/// registers, in order, when all of them fit, and otherwise the whole
/// argument goes on the stack, at its alignment, after the arguments before
/// it there; an argument after it can take registers again.  A string, a
/// slice and an interface are records of their words, as Go's debug
/// information gives them, and an array of more than one element is never in
/// registers.  The stack arguments start a word above the stack pointer at
/// entry, past the return address (the slot AArch64 keeps for the link
/// register).
///
//===----------------------------------------------------------------------===//

#include "SourceParameterPlacementDetail.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/low/GoCallContract.h"

#include "llvm/Support/MathExtras.h"

using namespace neverd;
using namespace neverd::source_placement;

namespace {

/// Where the stack arguments start, from the stack pointer at entry.
constexpr int64_t kStackArgumentBase = 8;

/// A word: the widest scalar a register holds, and the largest alignment.
constexpr uint16_t kWordBytes = 8;

/// Whether the layout of \p Type says how Go passes it: its scalars and
/// their classes, through its records and arrays, at most \p Budget parts.
bool described(const TypeRef &Type, unsigned &Budget) {
  if (!Type || !Budget)
    return false;
  --Budget;
  switch (Type->Kind) {
  case NdTypeKind::Int:
  case NdTypeKind::Ptr:
    return Type->Size > 0 && Type->Size <= kWordBytes;
  case NdTypeKind::Float:
    return Type->Size == 4 || Type->Size == 8;
  case NdTypeKind::Struct:
    if (Type->IsEnum)
      return Type->Size > 0 && Type->Size <= kWordBytes;
    // A record without members is an empty one, struct{}, only when it has
    // no bytes: else its layout is unknown.
    if (Type->IsUnion || Type->Fields.size() != Type->FieldOffsets.size() ||
        (Type->Fields.empty() && Type->Size != 0))
      return false;
    for (const TypeRef &Field : Type->Fields)
      if (!described(Field, Budget))
        return false;
    return true;
  case NdTypeKind::Array:
    return Type->ArrayCount == 0 || described(Type->ElemType, Budget);
  default:
    return false;
  }
}

/// The alignment Go gives a value of \p Type, a described one: its widest
/// scalar's, at most a word's.
uint16_t alignment(const TypeRef &Type) {
  switch (Type->Kind) {
  case NdTypeKind::Struct: {
    if (Type->IsEnum)
      return std::clamp<uint16_t>(Type->Size, 1, kWordBytes);
    uint16_t Align = 1;
    for (const TypeRef &Field : Type->Fields)
      Align = std::max(Align, alignment(Field));
    return Align;
  }
  case NdTypeKind::Array:
    return Type->ArrayCount ? alignment(Type->ElemType) : 1;
  default:
    return std::clamp<uint16_t>(Type->Size, 1, kWordBytes);
  }
}

/// Go's register assignment of one argument, scalar by scalar.
class Assignment {
public:
  Assignment(llvm::ArrayRef<uint64_t> Integer,
             llvm::ArrayRef<uint64_t> Floating)
      : Integer(Integer), Floating(Floating) {}

  /// Assigns the argument \p Type, a described one, to registers: its pieces,
  /// or none when it does not fit, which leaves the registers as they were.
  std::optional<std::vector<SourceParameterPiece>> take(const TypeRef &Type) {
    const size_t FirstInteger = NextInteger, FirstFloating = NextFloating;
    Pieces.clear();
    if (assign(Type, 0))
      return std::move(Pieces);
    NextInteger = FirstInteger;
    NextFloating = FirstFloating;
    return std::nullopt;
  }

private:
  bool assign(const TypeRef &Type, uint16_t Offset) {
    switch (Type->Kind) {
    case NdTypeKind::Int:
    case NdTypeKind::Ptr:
      return scalar(SourceABICarrierKind::IntegerRegister, Integer, NextInteger,
                    Offset, Type->Size);
    case NdTypeKind::Float:
      return scalar(SourceABICarrierKind::FloatingRegister, Floating,
                    NextFloating, Offset, Type->Size);
    case NdTypeKind::Struct:
      if (Type->IsEnum)
        return scalar(SourceABICarrierKind::IntegerRegister, Integer,
                      NextInteger, Offset, Type->Size);
      for (size_t I = 0; I < Type->Fields.size(); ++I)
        if (!assign(Type->Fields[I],
                    static_cast<uint16_t>(Offset + Type->FieldOffsets[I])))
          return false;
      return true;
    case NdTypeKind::Array:
      // An array of no element takes nothing, one of one element takes its
      // element's registers, and a longer one goes on the stack.
      if (Type->ArrayCount == 0)
        return true;
      return Type->ArrayCount == 1 && assign(Type->ElemType, Offset);
    default:
      return false;
    }
  }

  bool scalar(SourceABICarrierKind Kind, llvm::ArrayRef<uint64_t> Bank,
              size_t &Next, uint16_t Offset, uint16_t Bytes) {
    if (Next == Bank.size())
      return false;
    Pieces.push_back(registerPiece(Kind, Bank[Next++], Offset, Bytes));
    return true;
  }

  llvm::ArrayRef<uint64_t> Integer, Floating;
  size_t NextInteger = 0, NextFloating = 0;
  std::vector<SourceParameterPiece> Pieces;
};

} // namespace

std::optional<SourceParameterPlacement>
neverd::placeGoParameters(Arch A, llvm::ArrayRef<TypeRef> ParamTypes) {
  const llvm::ArrayRef<uint64_t> Integer = goIntegerArgumentRegisters(A);
  const llvm::ArrayRef<uint64_t> Floating = goFloatArgumentRegisters(A);
  if (Integer.empty() || Floating.empty())
    return std::nullopt;
  SourceParameterPlacement Placement;
  Assignment Registers(Integer, Floating);
  int64_t NextStack = kStackArgumentBase;
  for (const TypeRef &Type : ParamTypes) {
    // An argument whose layout does not say how Go passes it leaves the
    // registers of every one after it in doubt.
    unsigned Budget = limits::ir::kSourceParameterPlacementMaxScalarLeaves;
    if (!described(Type, Budget))
      break;
    if (auto Pieces = Registers.take(Type)) {
      Placement.Parameters.push_back(std::move(*Pieces));
      continue;
    }
    NextStack = static_cast<int64_t>(
        llvm::alignTo(static_cast<uint64_t>(NextStack), alignment(Type)));
    Placement.Parameters.push_back({stackPiece(NextStack, 0, Type->Size)});
    NextStack += Type->Size;
  }
  return Placement;
}
