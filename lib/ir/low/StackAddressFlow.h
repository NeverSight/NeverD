//===- StackAddressFlow.h - Addresses derived from one root ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which registers and temporaries of a body may hold an address at a known
/// distance from one root: the stack pointer a function is entered with, or
/// the pointer one of its argument registers holds there.  The summaries of
/// what a body reads through such an address share this one walk.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_STACKADDRESSFLOW_H
#define NEVERD_LIB_IR_LOW_STACKADDRESSFLOW_H

#include "CallStackOffsets.h"

#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>

namespace neverd {

/// The bytes of the x86-64 general registers in the register space.
inline constexpr uint64_t kX64GPRBytes = 16 * 8;

/// A value's relation to the root: unrelated, a byte offset from it in
/// [Lo, Hi], or an address of the root's object whose offset is not known.
struct StackValue {
  enum Kind : uint8_t { Unrelated, Range, Unknown };
  Kind K = Unrelated;
  int64_t Lo = 0;
  int64_t Hi = 0;

  static StackValue at(int64_t Offset) { return {Range, Offset, Offset}; }
  static StackValue unknown() { return {Unknown, 0, 0}; }
  /// The one offset the value holds, where it is known.
  std::optional<int64_t> exact() const {
    return K == Range && Lo == Hi ? std::optional(Lo) : std::nullopt;
  }
  StackValue shifted(int64_t Min, int64_t Max, bool Subtract = false) const {
    int64_t First, Last;
    const bool Overflow = Subtract ? llvm::SubOverflow(Lo, Max, First) ||
                                         llvm::SubOverflow(Hi, Min, Last)
                                   : llvm::AddOverflow(Lo, Min, First) ||
                                         llvm::AddOverflow(Hi, Max, Last);
    return Overflow ? unknown() : StackValue{K, First, Last};
  }
  bool operator==(const StackValue &) const = default;
};

inline StackValue joinStack(const StackValue &A, const StackValue &B) {
  if (A.K == StackValue::Unrelated)
    return B;
  if (B.K == StackValue::Unrelated)
    return A;
  if (A.K == StackValue::Unknown || B.K == StackValue::Unknown)
    return StackValue::unknown();
  return {StackValue::Range, std::min(A.Lo, B.Lo), std::max(A.Hi, B.Hi)};
}

/// Temporaries and whole x86-64 GPRs, keyed by (is temporary, offset).
using StackKey = std::pair<bool, uint64_t>;
using StackState = std::map<StackKey, StackValue>;

inline std::optional<StackKey> stackKeyOf(const NdVar &V) {
  if (V.isTemp())
    return StackKey{true, V.Offset};
  if (V.isReg() && V.Offset < kX64GPRBytes)
    return StackKey{false, V.Offset / 8 * 8};
  return std::nullopt;
}

/// Only a whole 8-byte value carries an address.
inline bool wholeWord(const NdVar &V) {
  return V.Size == 8 && (!V.isReg() || V.Offset % 8 == 0);
}

/// Whether \p Op computes a value that can carry on an address it is given
/// where no state keeps it: in a vector register, or as part of a wider value
/// (`movq xmm0, rax`).
inline bool computesUntracked(const LowOp &Op) {
  switch (Op.Opcode) {
  case NdOp::LOAD:
  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD:
  case NdOp::ATOMIC_CMPXCHG:
  case NdOp::CALL:
  case NdOp::INDIR_CALL:
    return false;
  default:
    return Op.Output.Size >= 8 &&
           (!stackKeyOf(Op.Output) || !wholeWord(Op.Output));
  }
}

/// Whether two register or temporary values share a byte.
inline bool sharesBytes(const NdVar &A, const NdVar &B) {
  return A.Space == B.Space && (A.isReg() || A.isTemp()) && A.Size && B.Size &&
         A.Offset < B.Offset + B.Size && B.Offset < A.Offset + A.Size;
}

inline StackValue stackValueOf(const StackState &S, const NdVar &V) {
  auto Key = stackKeyOf(V);
  if (!Key || !wholeWord(V))
    return {};
  auto It = S.find(*Key);
  return It == S.end() ? StackValue{} : It->second;
}

/// Join \p From into \p Into, what a block is entered with: a value either
/// side relates to the root may be that address.  With \p Widen a value that
/// still changes is taken for an unknown offset.  Whether \p Into changed.
inline bool joinStackState(StackState &Into, const StackState &From,
                           bool Widen) {
  bool Changed = false;
  for (const auto &[Key, Value] : From) {
    StackValue &Slot = Into[Key];
    const StackValue Next = joinStack(Slot, Value);
    if (Next == Slot)
      continue;
    Slot = Widen ? StackValue::unknown() : Next;
    Changed = true;
  }
  return Changed;
}

/// The transfer of the operations that only compute a value, over one body.
class StackAddressFlow {
public:
  /// \p Kept is a register that always holds an address of the root's object,
  /// as the stack pointer does.
  explicit StackAddressFlow(CallRegisterBodyView F,
                            std::optional<StackKey> Kept = std::nullopt)
      : Body(F), Kept(Kept) {}

  void set(StackState &S, const NdVar &V, StackValue Value) const;

  /// Apply \p Op where it only copies, selects, adds or subtracts, or writes a
  /// constant whatever its operands held.  False leaves \p S as it was.
  bool compute(const LowOp &Op, StackState &S);

  /// Any other operation on a whole address may still yield one, at an offset
  /// this does not follow (masking its alignment bits, for example).
  void obscure(const LowOp &Op, StackState &S) const;

private:
  CallRegisterBodyView Body;
  std::optional<StackKey> Kept;
  std::optional<CallStackOffsets> ScalarOffsets;
};

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_STACKADDRESSFLOW_H
