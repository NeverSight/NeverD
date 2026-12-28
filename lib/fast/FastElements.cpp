//===- FastElements.cpp - One operation on every element ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastElements.h"

#include "neverd/fast/Limits.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <limits>

using namespace neverd;
using namespace neverd::fast;

namespace {

uint64_t onesOf(unsigned Bytes) {
  return Bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (Bytes * 8)) - 1;
}

bool sameOperand(const NdVar *A, const NdVar *B) {
  return A == B || (A && B && A->Space == B->Space && A->Offset == B->Offset &&
                    A->Size == B->Size);
}

/// Whether \p Opcode only computes its output, which nothing needs to follow
/// where nothing reads it.
bool onlyComputes(NdOp Opcode) {
  switch (Opcode) {
  case NdOp::COPY:
  case NdOp::SUBBYTES:
  case NdOp::CONCAT:
  case NdOp::SELECT:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::INT_ADD:
  case NdOp::INT_SUB:
  case NdOp::INT_MULT:
  case NdOp::INT_AND:
  case NdOp::INT_OR:
  case NdOp::INT_LEFT:
  case NdOp::INT_RIGHT:
  case NdOp::INT_ASHR:
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
    return true;
  default:
    return false;
  }
}

} // namespace

const ElementRuns::Known &ElementRuns::of(const NdVar &V,
                                          Known &Constant) const {
  if (V.isConst() && V.Size <= 8) {
    Constant.Is = Known::Number;
    Constant.Bits = V.Offset & onesOf(V.Size);
    return Constant;
  }
  if (V.isTemp())
    if (const uint32_t At = GivenBy[(V.Offset - TmpBase) / TmpStride])
      return Found[At - 1];
  Constant.Is = Known::Nothing;
  return Constant;
}

/// What a SELECT gives: by a bit of a mask one element or zero, another or
/// all ones; by a comparison of two elements all ones or zero, or one of them.
ElementRuns::Known ElementRuns::afterChoice(const LowOp &Op,
                                            uint32_t Written) const {
  Known Condition, Held, Else, Result;
  const Known &C = of(Op.Inputs[0], Condition);
  const Known &X = of(Op.Inputs[1], Held);
  const Known &Y = of(Op.Inputs[2], Else);
  const unsigned Bytes = Op.Output.Size;
  if (C.Is == Known::Number)
    return C.Bits ? X : Y;
  if ((C.Is != Known::Bit && C.Is != Known::Test) || C.Written != Written ||
      Bytes > 8)
    return Result;
  const auto Run = [&](ElementOperation::Kind Does, NdOp Opcode, const NdVar *A,
                       const NdVar *B, const NdVar *Third) {
    Result.Code = elementCode(Does, Opcode, Bytes);
    if (!Result.Code)
      return;
    Result.Is = Known::Run;
    Result.Bytes = static_cast<uint8_t>(Bytes);
    Result.First = C.Is == Known::Bit ? C.First : C.First / Bytes;
    Result.Count = 1;
    Result.Written = Written;
    Result.A = A;
    Result.B = B;
    Result.C = Third;
  };
  const bool OrZero = Y.Is == Known::Number && Y.Bits == 0;
  const auto IsPart = [&](const Known &K, unsigned At) {
    return K.Is == Known::Part && K.Bytes == Bytes && K.First == At &&
           K.Written == Written;
  };
  if (C.Is == Known::Bit) {
    const unsigned At = C.First * Bytes;
    if (OrZero && X.Is == Known::Number) {
      if (X.Bits == onesOf(Bytes))
        Run(ElementOperation::Ones, NdOp::SELECT, C.A, nullptr, nullptr);
      else if (X.Bits == uint64_t{1} << (Bytes * 8 - 1))
        Run(ElementOperation::Signs, NdOp::SELECT, C.A, nullptr, nullptr);
    } else if (OrZero && IsPart(X, At)) {
      Run(ElementOperation::Kept, NdOp::SELECT, C.A, X.A, nullptr);
    } else if (IsPart(X, At) && IsPart(Y, At)) {
      Run(ElementOperation::Merged, NdOp::SELECT, Y.A, C.A, X.A);
    }
    return Result;
  }
  if (C.Bytes != Bytes)
    return Result;
  if (OrZero && X.Is == Known::Number && X.Bits == onesOf(Bytes)) {
    if (C.Opcode == NdOp::INT_EQUAL)
      Run(ElementOperation::Equal, NdOp::INT_EQUAL, C.A, C.B, nullptr);
    else if (C.Opcode == NdOp::INT_SLESS)
      Run(ElementOperation::Greater, NdOp::INT_SLESS, C.B, C.A, nullptr);
  } else if (IsPart(X, C.First) && IsPart(Y, C.First)) {
    if (sameOperand(X.A, C.A) && sameOperand(Y.A, C.B))
      Run(ElementOperation::Least, C.Opcode, C.A, C.B, nullptr);
    else if (sameOperand(X.A, C.B) && sameOperand(Y.A, C.A))
      Run(ElementOperation::Greatest, C.Opcode, C.A, C.B, nullptr);
  }
  return Result;
}

/// Whether \p K is the highest bit of an element, as Top or as the element
/// moved down to it.
bool ElementRuns::isTop(const Known &K) {
  return K.Is == Known::Top ||
         (K.Is == Known::Run && K.Count == 1 && !K.B &&
          K.Bits == K.Bytes * 8u - 1 &&
          K.Code ==
              elementCode(ElementOperation::Each, NdOp::INT_RIGHT, K.Bytes));
}

/// Whether \p K is what a mask says of an element, as the number 0 or 1.
bool ElementRuns::isFlag(const Known &K) {
  return isTop(K) || K.Is == Known::Test || K.Is == Known::SharedTest;
}

/// The flag \p K of an element, moved up by \p At, as the part of a mask it
/// is; nothing where it is not at its element's number.
ElementRuns::Known ElementRuns::gathered(const Known &K, unsigned At) {
  Known Result;
  const bool Top = isTop(K);
  if (!isFlag(K) || K.First != (Top ? At : At * K.Bytes))
    return Result;
  Result = K;
  Result.Code =
      Top ? elementCode(ElementOperation::Gathered, NdOp::INT_OR, K.Bytes)
          : elementCode(K.Is == Known::Test ? ElementOperation::Compared
                                            : ElementOperation::Tested,
                        K.Opcode, K.Bytes);
  Result.Is = Result.Code ? Known::Run : Known::Nothing;
  Result.First = static_cast<uint16_t>(At);
  Result.Count = 1;
  Result.Bits = 0;
  return Result;
}

/// The elements of \p Low with those of \p High after them.
ElementRuns::Known ElementRuns::sideBySide(const Known &High,
                                           const Known &Low) {
  Known Result;
  const auto Elements = [](const Known &K) {
    return K.Is == Known::Moves                            ? K.Count
           : K.Is == Known::Part && K.First % K.Bytes == 0 ? uint16_t(1)
                                                           : uint16_t(0);
  };
  const size_t Both = size_t(Elements(Low)) + Elements(High);
  if (!Elements(Low) || !Elements(High) || Low.Bytes != High.Bytes ||
      Low.Written != High.Written ||
      Taken.size() + Both > std::numeric_limits<uint16_t>::max())
    return Result;
  const auto Append = [&](const Known &K) {
    if (K.Is == Known::Part)
      Taken.push_back({K.A, uint32_t(K.First / K.Bytes)});
    else
      for (unsigned I = 0; I != K.Count; ++I)
        Taken.push_back(Moved(Taken[K.First + I]));
  };
  Result.Is = Known::Moves;
  Result.Bytes = Low.Bytes;
  Result.Written = Low.Written;
  Result.Count = static_cast<uint16_t>(Both);
  if (Low.Is == Known::Moves && size_t(Low.First) + Low.Count == Taken.size()) {
    Result.First = Low.First;
  } else {
    Result.First = static_cast<uint16_t>(Taken.size());
    Append(Low);
  }
  Append(High);
  return Result;
}

/// Where the elements \p K puts side by side are those an instruction moves
/// within a register of \p Size bytes, makes \p K that operation.
void ElementRuns::nameMoves(Known &K, unsigned Size) const {
  if (K.Bytes > 4 || K.Count * K.Bytes != Size)
    return;
  const llvm::ArrayRef<Moved> Each =
      llvm::ArrayRef(Taken).slice(K.First, K.Count);
  const NdVar *A = Each[0].From, *B = Each[1].From;
  uint64_t Order = 0;
  for (unsigned I = 0; I != 4; ++I)
    Order |= uint64_t(Each[I].Element & 3) << (2 * I);
  for (const auto Does : {ElementOperation::Low, ElementOperation::High,
                          ElementOperation::Shuffled}) {
    if (Does == ElementOperation::Shuffled && K.Bytes != 4)
      continue;
    bool Fits = true;
    for (unsigned I = 0; I != K.Count && Fits; ++I) {
      const MovedElement From = movedElement(Does, K.Bytes, I, Order);
      Fits = Each[I].Element == From.Element &&
             sameOperand(Each[I].From, From.Second ? B : A);
    }
    if (!Fits)
      continue;
    K.Is = Known::Run;
    K.Code = elementCode(Does, NdOp::CONCAT, K.Bytes);
    K.First = 0;
    K.A = A;
    K.B = Does == ElementOperation::Shuffled ? nullptr : B;
    K.Bits = Does == ElementOperation::Shuffled ? Order : 0;
    return;
  }
}

/// Whether \p K, what \p Op gives, is every element of its operands.
bool ElementRuns::whole(const Known &K, const LowOp &Op) {
  if (K.Is != Known::Run || K.First != 0 || K.Count < 2)
    return false;
  if (elementOperation(K.Code).makesMask())
    return K.A->Size >= limits::kMinElementRunBytes &&
           K.Count * K.Bytes == K.A->Size && (!K.B || K.B->Size == K.A->Size) &&
           Op.Output.Size * 8u >= K.Count;
  if (K.Count * K.Bytes != Op.Output.Size)
    return false;
  const auto Vector = [&](const NdVar *V) {
    return V && V->Size == Op.Output.Size;
  };
  const auto Mask = [&](const NdVar *V) {
    return V && V->Size <= 8 && V->Size * 8u >= K.Count;
  };
  switch (elementOperation(K.Code).Does) {
  case ElementOperation::Each:
  case ElementOperation::Shuffled:
    return Vector(K.A) && (!K.B || Vector(K.B));
  case ElementOperation::Signs:
  case ElementOperation::Ones:
    return Mask(K.A);
  case ElementOperation::Kept:
    return Mask(K.A) && Vector(K.B);
  case ElementOperation::Merged:
    return Vector(K.A) && Mask(K.B) && Vector(K.C);
  default:
    return Vector(K.A) && Vector(K.B);
  }
}

llvm::ArrayRef<ElementRuns::Kept>
ElementRuns::find(llvm::ArrayRef<LowOp> Lifted) {
  Keeps.clear();
  // Elements are put together to at least one register of 16 bytes, or are
  // those of one.
  if (Lifted.size() < limits::kMinElementRun ||
      llvm::none_of(Lifted, [](const LowOp &Op) {
        return (Op.Opcode == NdOp::CONCAT &&
                Op.Output.Size >= limits::kMinElementRunBytes) ||
               (Op.Opcode == NdOp::SUBBYTES &&
                Op.Inputs[0].Size >= limits::kMinElementRunBytes);
      }))
    return {};
  const size_t Count = Lifted.size();
  const size_t MaxSlots = Count * limits::kMaxElementRunSlots;
  Found.assign(Count, Known());
  Earlier.assign(Count, 0);
  Taken.clear();
  std::fill_n(GivenBy.begin(), SlotsUsed, 0);
  SlotsUsed = 0;
  uint32_t Written = 0;
  bool Any = false;
  for (size_t I = 0; I != Count; ++I) {
    const LowOp &Op = Lifted[I];
    for (unsigned K = 0; K != Op.NumInputs; ++K)
      if (Op.Inputs[K].isTemp() &&
          (Op.Inputs[K].Offset < TmpBase ||
           (Op.Inputs[K].Offset - TmpBase) % TmpStride ||
           (Op.Inputs[K].Offset - TmpBase) / TmpStride >= GivenBy.size()))
        return {};
    Known K;
    K.Written = Written;
    Known One, Two;
    const unsigned Bytes = Op.Output.Size;
    switch (Op.Opcode) {
    case NdOp::COPY:
      if (Op.NumInputs == 1 && Op.Inputs[0].Size == Bytes)
        K = of(Op.Inputs[0], One);
      break;
    case NdOp::SUBBYTES: {
      const NdVar &From = Op.Inputs[0];
      if (Op.NumInputs != 2 || !Op.Inputs[1].isConst())
        break;
      const uint64_t At = Op.Inputs[1].Offset;
      const Known &Whole = of(From, One);
      if (At + Bytes > From.Size || Bytes > 8)
        break;
      if (Whole.Is == Known::Number) {
        K.Is = Known::Number;
        K.Bits = (Whole.Bits >> (At * 8)) & onesOf(Bytes);
      } else if (Whole.Is == Known::Bit && At == 0) {
        K = Whole;
      } else if (isTop(Whole) && At == 0) {
        K = Whole;
        K.Is = Known::Top;
      } else if (Bytes < From.Size && !From.isConst()) {
        K.Is = Known::Part;
        K.Bytes = static_cast<uint8_t>(Bytes);
        K.First = static_cast<uint16_t>(At);
        K.A = &From;
      }
      break;
    }
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT: {
      const Known &X = of(Op.Inputs[0], One);
      if (Op.NumInputs == 1 && X.Is == Known::Part && Bytes <= 8 &&
          X.Bytes * 2u == Bytes) {
        K = X;
        K.Is = Known::Widened;
        K.Opcode = Op.Opcode;
        K.Bytes = static_cast<uint8_t>(Bytes);
      } else if (Op.Opcode == NdOp::INT_ZEXT && isFlag(X)) {
        K = X;
        if (isTop(X))
          K.Is = Known::Top;
      }
      break;
    }
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_EQUAL: {
      const Known &X = of(Op.Inputs[0], One);
      const Known &Y = of(Op.Inputs[1], Two);
      if (X.Is == Known::Number && Y.Is == Known::Number) {
        if (Op.Opcode == NdOp::INT_LESS) {
          K.Is = Known::Number;
          K.Bits = X.Bits < Y.Bits;
        }
      } else if (X.Is == Known::Part && Y.Is == Known::Part &&
                 X.First == Y.First && X.Bytes == Y.Bytes &&
                 X.First % X.Bytes == 0 && X.Written == Written &&
                 Y.Written == Written) {
        K.Is = Known::Test;
        K.Opcode = Op.Opcode;
        K.Bytes = X.Bytes;
        K.First = X.First;
        K.A = X.A;
        K.B = Y.A;
      } else if (X.Is == Known::Shared && Y.Is == Known::Number &&
                 Y.Bits == 0 && X.Written == Written) {
        K = X;
        K.Is = Known::SharedTest;
        K.Opcode = Op.Opcode;
      }
      break;
    }
    case NdOp::SELECT:
      if (Op.NumInputs == 3)
        K = afterChoice(Op, Written);
      break;
    case NdOp::INT_AND: {
      const Known &X = of(Op.Inputs[0], One);
      const Known &Y = of(Op.Inputs[1], Two);
      if (X.Is == Known::Part && Y.Is == Known::Part && X.Bytes == Bytes &&
          Y.Bytes == Bytes && X.First == Y.First && X.First % Bytes == 0 &&
          X.Written == Written && Y.Written == Written) {
        K = X;
        K.Is = Known::Shared;
        K.B = Y.A;
        break;
      }
      if (Y.Is != Known::Number || Y.Bits != 1 || Op.Inputs[0].isConst() ||
          Op.Inputs[0].Size > 8)
        break;
      if (isTop(X)) {
        K = X;
        K.Is = Known::Top;
      } else if (X.Is == Known::Moved) {
        K = X;
        K.Is = Known::Bit;
      } else {
        K.Is = Known::Bit;
        K.A = &Op.Inputs[0];
      }
      break;
    }
    case NdOp::INT_OR: {
      // A mask, a bit more of it with each: the first one or'd with nothing.
      const Known &X = of(Op.Inputs[0], One);
      const Known &Y = of(Op.Inputs[1], Two);
      const auto Bits = [](const Known &Of) {
        return isFlag(Of) ? gathered(Of, 0) : Of;
      };
      const auto IsMask = [&](const Known &Of) {
        return Of.Is == Known::Run && Of.Written == Written &&
               elementOperation(Of.Code).makesMask();
      };
      const Known Low = Bits(X), High = Bits(Y);
      if (!IsMask(High))
        break;
      if (Low.Is == Known::Number && Low.Bits == 0) {
        K = High;
      } else if (IsMask(Low) && High.Code == Low.Code &&
                 High.First == Low.First + Low.Count &&
                 sameOperand(High.A, Low.A) && sameOperand(High.B, Low.B)) {
        K = Low;
        K.Count = static_cast<uint16_t>(Low.Count + High.Count);
        Any |= whole(K, Op);
      }
      break;
    }
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_MULT:
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR: {
      if (Op.NumInputs != 2 || Bytes > 8)
        break;
      const Known &X = of(Op.Inputs[0], One);
      const Known &Y = of(Op.Inputs[1], Two);
      const bool ByNumber = Y.Is == Known::Number;
      // Each element shifted by one of its own is another instruction, which
      // the lifter checks the counts of.
      const bool Shifts = Op.Opcode == NdOp::INT_LEFT ||
                          Op.Opcode == NdOp::INT_RIGHT ||
                          Op.Opcode == NdOp::INT_ASHR;
      if (Shifts && !ByNumber)
        break;
      if (X.Is == Known::Part && X.Bytes == Bytes && X.First % Bytes == 0 &&
          X.Written == Written &&
          (ByNumber || (Y.Is == Known::Part && Y.Bytes == Bytes &&
                        Y.First == X.First && Y.Written == Written))) {
        K.Code = elementCode(ElementOperation::Each, Op.Opcode, Bytes);
        if (!K.Code)
          break;
        K.Is = Known::Run;
        K.Bytes = static_cast<uint8_t>(Bytes);
        K.First = static_cast<uint16_t>(X.First / Bytes);
        K.Count = 1;
        K.A = X.A;
        K.B = ByNumber ? nullptr : Y.A;
        K.Bits = ByNumber ? Y.Bits : 0;
      } else if (Op.Opcode == NdOp::INT_MULT && X.Is == Known::Widened &&
                 Y.Is == Known::Widened && X.Opcode == Y.Opcode &&
                 X.Bytes == Bytes && Y.Bytes == Bytes && X.First == Y.First &&
                 X.First % Bytes == 0 && X.Written == Written &&
                 Y.Written == Written) {
        K.Is = Known::Run;
        K.Code = elementCode(ElementOperation::Halves, X.Opcode, Bytes);
        K.Bytes = static_cast<uint8_t>(Bytes);
        K.First = static_cast<uint16_t>(X.First / Bytes);
        K.Count = 1;
        K.A = X.A;
        K.B = Y.A;
      } else if (Op.Opcode == NdOp::INT_LEFT && ByNumber && isFlag(X) &&
                 X.Written == Written && Y.Bits < Bytes * 8) {
        K = gathered(X, static_cast<unsigned>(Y.Bits));
      } else if (Op.Opcode == NdOp::INT_RIGHT && ByNumber && Y.Bits < 64 &&
                 !Op.Inputs[0].isConst()) {
        K.Is = Known::Moved;
        K.First = static_cast<uint16_t>(Y.Bits);
        K.A = &Op.Inputs[0];
      }
      break;
    }
    case NdOp::CONCAT: {
      const Known &High = of(Op.Inputs[0], One);
      const Known &Low = of(Op.Inputs[1], Two);
      if (High.Is == Known::Run && Low.Is == Known::Run &&
          High.Code == Low.Code && !elementOperation(Low.Code).makesMask() &&
          High.First == Low.First + Low.Count && High.Written == Written &&
          Low.Written == Written && High.Bits == Low.Bits &&
          sameOperand(High.A, Low.A) && sameOperand(High.B, Low.B) &&
          sameOperand(High.C, Low.C)) {
        K = Low;
        K.Count = static_cast<uint16_t>(Low.Count + High.Count);
        Any |= whole(K, Op);
      } else if (High.Written == Written && Low.Written == Written) {
        K = sideBySide(High, Low);
        if (K.Is == Known::Moves && Bytes >= limits::kMinElementRunBytes) {
          nameMoves(K, Bytes);
          Any |= whole(K, Op);
        }
      }
      break;
    }
    default:
      break;
    }
    Found[I] = K;
    if (Op.Output.isTemp()) {
      const uint64_t Slot = (Op.Output.Offset - TmpBase) / TmpStride;
      if (Op.Output.Offset < TmpBase ||
          (Op.Output.Offset - TmpBase) % TmpStride || Slot >= MaxSlots)
        return {};
      if (Slot >= GivenBy.size())
        GivenBy.resize(Slot + 1, 0);
      SlotsUsed = std::max<size_t>(SlotsUsed, Slot + 1);
      // The lifter adds up an address in one temporary. What was read of it
      // before is no part of a run that goes on after.
      Earlier[I] = GivenBy[Slot];
      Written += Earlier[I] != 0;
      GivenBy[Slot] = static_cast<uint32_t>(I + 1);
    } else if (Op.Output.isReg() && Op.Output.Size) {
      ++Written;
    }
  }
  if (!Any)
    return {};

  // Backwards, what something kept needs, and each run in place of the
  // operations that put it together.
  Needed.assign(Count, 0);
  const auto Need = [&](const NdVar *V) {
    if (V && V->isTemp())
      if (const uint32_t At = GivenBy[(V->Offset - TmpBase) / TmpStride])
        Needed[At - 1] = 1;
  };
  for (size_t I = Count; I-- != 0;) {
    const LowOp &Op = Lifted[I];
    if (Op.Output.isTemp()) {
      GivenBy[(Op.Output.Offset - TmpBase) / TmpStride] = Earlier[I];
      if (!Needed[I] && onlyComputes(Op.Opcode))
        continue;
    }
    Kept &Keep = Keeps.emplace_back();
    Keep.At = static_cast<uint32_t>(I);
    const Known &K = Found[I];
    if ((Op.Opcode != NdOp::CONCAT && Op.Opcode != NdOp::INT_OR) ||
        !whole(K, Op)) {
      for (unsigned J = 0; J != Op.NumInputs; ++J)
        Need(&Op.Inputs[J]);
      continue;
    }
    Keep.Elements = K.Code;
    Keep.Inputs[Keep.NumInputs++] = *K.A;
    if (K.B)
      Keep.Inputs[Keep.NumInputs++] = *K.B;
    else if (elementOperation(K.Code).Does == ElementOperation::Each)
      Keep.Inputs[Keep.NumInputs++] = NdVar::cst(K.Bits, K.Bytes);
    else if (elementOperation(K.Code).Does == ElementOperation::Shuffled)
      Keep.Inputs[Keep.NumInputs++] = NdVar::cst(K.Bits, 1);
    if (K.C)
      Keep.Inputs[Keep.NumInputs++] = *K.C;
    Need(K.A);
    Need(K.B);
    Need(K.C);
  }
  if (llvm::none_of(Keeps, [](const Kept &K) { return K.Elements; }))
    return {};
  std::reverse(Keeps.begin(), Keeps.end());
  return Keeps;
}
