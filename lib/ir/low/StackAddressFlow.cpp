//===- StackAddressFlow.cpp - Addresses derived from one root ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "StackAddressFlow.h"

#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIntrinsicOutputs.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/StackProbeIndex.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"

#include <limits>

namespace neverd {

void StackAddressFlow::set(StackState &S, const NdVar &V,
                           StackValue Value) const {
  const auto Key = stackKeyOf(V);
  if (!Key)
    return;
  if (!wholeWord(V))
    // A byte or word register write leaves the rest of a stack address
    // intact. Its new offset is unknown, not unrelated to the stack.
    // The lifter emits a separate whole-register ZEXT for 32-bit writes.
    Value = V.isReg() && S.count(*Key) ? StackValue::unknown() : StackValue{};
  // The stack pointer always addresses the stack.
  if (Kept && *Key == *Kept && Value.K == StackValue::Unrelated)
    Value = StackValue::unknown();
  if (Value.K == StackValue::Unrelated)
    S.erase(*Key);
  else
    S[*Key] = Value;
}

bool StackAddressFlow::probesStack(const LowOp &Op) const {
  return Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst() &&
         libc::stackProbeEffect(Img, Op.Inputs[0].Offset, StackProbes) ==
             libc::StackProbeEffect::Probe;
}

std::set<va_t> StackAddressFlow::stackProbes() const {
  std::set<va_t> Probes;
  for (const LowBlock &Block : Body.Blocks)
    for (const LowOp &Op : Block.Ops)
      if (probesStack(Op))
        Probes.insert(Op.Inputs[0].Offset);
  return Probes;
}

bool StackAddressFlow::guard(const LowBlock &Block, size_t I,
                             StackState &S) const {
  const LowOp &Op = Block.Ops[I];
  if (Op.Opcode == NdOp::CALL) {
    if (!Op.NumInputs || !Op.Inputs[0].isConst())
      return false;
    const std::vector<va_t> &Checks = Img.DynInfo.SecurityCookieCheckVAs;
    if (std::binary_search(Checks.begin(), Checks.end(),
                           va_t(Op.Inputs[0].Offset))) {
      set(S, NdVar::reg(x86reg::RCX, 8), {});
      return true;
    }
    return probesStack(Op);
  }
  if (Op.Opcode != NdOp::INT_XOR || Op.NumInputs != 2 ||
      !wholeWord(Op.Output) || !Img.DynInfo.SecurityCookieRVA)
    return false;
  LoadedCallSlotProof Proof;
  Proof.AllowAlignmentChecks = true;
  for (const unsigned K : {0u, 1u})
    if (stackValueOf(S, Op.Inputs[K]).K != StackValue::Unrelated &&
        loadedCallSlot(Body.Blocks, Block, I, Op.Inputs[1 - K], &Proof) ==
            Img.Base + Img.DynInfo.SecurityCookieRVA) {
      set(S, Op.Output, {});
      return true;
    }
  return false;
}

std::optional<std::pair<int64_t, int64_t>>
StackAddressFlow::bounds(const LowOp &Op, unsigned K) {
  if (Op.Inputs[K].isConst()) {
    const auto Bits = static_cast<int64_t>(Op.Inputs[K].Offset);
    return std::pair{Bits, Bits};
  }
  if (!ScalarOffsets)
    ScalarOffsets = finiteCallStackOffsets(Body, stackProbes());
  if (const auto At = ScalarOffsets->find({&Op, K}); At != ScalarOffsets->end())
    return At->second;
  return std::nullopt;
}

bool StackAddressFlow::compute(const LowOp &Op, StackState &S) {
  const auto In = [&](unsigned K) {
    return K < Op.NumInputs ? stackValueOf(S, Op.Inputs[K]) : StackValue{};
  };
  const auto Offset =
      [&](unsigned K) -> std::optional<std::pair<int64_t, int64_t>> {
    if (Op.NumInputs != 2 || Op.Output.Size != 8 || Op.Inputs[0].Size != 8 ||
        Op.Inputs[1].Size != 8)
      return std::nullopt;
    return bounds(Op, K);
  };
  // Reuse the register-read proof: a whole absorbing write has no old
  // address dependence. set still retains untouched bytes of a partial
  // destination, so clearing AL cannot erase RAX's surviving high bits.
  if (isLowSelfXor(Op) || lowAbsorbingConstant(Op)) {
    set(S, Op.Output, {});
    return true;
  }
  switch (Op.Opcode) {
  case NdOp::COPY:
    set(S, Op.Output, In(0));
    return true;
  case NdOp::SELECT:
    set(S, Op.Output, joinStack(In(1), In(2)));
    return true;
  case NdOp::INT_ADD: {
    const StackValue A = In(0), B = In(1);
    StackValue Result;
    if (A.K != StackValue::Unrelated || B.K != StackValue::Unrelated)
      Result = StackValue::unknown();
    if (A.K == StackValue::Range && B.K == StackValue::Unrelated) {
      if (const auto Bounds = Offset(1))
        Result = A.shifted(Bounds->first, Bounds->second);
    } else if (B.K == StackValue::Range && A.K == StackValue::Unrelated)
      if (const auto Bounds = Offset(0))
        Result = B.shifted(Bounds->first, Bounds->second);
    set(S, Op.Output, Result);
    return true;
  }
  case NdOp::INT_SUB: {
    const StackValue A = In(0);
    StackValue Result;
    if (A.K != StackValue::Unrelated || In(1).K != StackValue::Unrelated)
      Result = StackValue::unknown();
    if (A.K == StackValue::Range && In(1).K == StackValue::Unrelated)
      if (const auto Bounds = Offset(1))
        Result = A.shifted(Bounds->first, Bounds->second, true);
    set(S, Op.Output, Result);
    return true;
  }
  default:
    return false;
  }
}

void StackAddressFlow::obscure(const LowBlock &Block, size_t I, StackState &S,
                               StackState *Sure) {
  const LowOp &Op = Block.Ops[I];
  if (Op.Opcode == NdOp::INTRINSIC && Block.ExceptionalSuccs.empty()) {
    if (const auto Copy = stackRepTransfer(Op)) {
      const auto Outputs = collectLowIntrinsicOutputBindings(
          Op, llvm::ArrayRef(Block.Ops).drop_front(I + 1),
          Copy->CountInput - 1);
      if (Outputs.size() + 1 == Copy->CountInput &&
          llvm::all_of(Outputs, wholeWord)) {
        // The cursor moves by at most count * width in either direction.
        // Include zero iterations. A missing or overflowing count never
        // justifies a finite offset.
        auto advance = [&](unsigned K) {
          const StackValue Address = stackValueOf(S, Op.Inputs[K]);
          if (stackValueOf(S, Op.Inputs[Copy->CountInput]).K !=
              StackValue::Unrelated)
            return StackValue::unknown();
          if (Address.K != StackValue::Range)
            return Address;
          const auto Count = bounds(Op, Copy->CountInput);
          if (!Count || Count->first < 0 ||
              Count->second >
                  std::numeric_limits<int64_t>::max() / Copy->ElementBytes)
            return StackValue::unknown();
          const int64_t Span = Count->second * Copy->ElementBytes;
          return Address.shifted(-Span, Span);
        };
        const StackValue First = advance(1);
        if (Outputs.size() == 2)
          set(S, Outputs.front(), advance(2));
        // The last binding carries RCX, zero even when the initial count
        // was zero. Its temporary can reuse an earlier stack calculation.
        set(S, Outputs.back(), {});
        set(S, Op.Output, First);
        // The binding collector returns only temporaries; each has a stack key.
        if (Sure)
          for (const auto &V : Outputs)
            Sure->erase(*stackKeyOf(V));
        return;
      }
    }
  }
  StackValue Result;
  if (wholeWord(Op.Output))
    for (unsigned K = 0; K < Op.NumInputs; ++K)
      if (stackValueOf(S, Op.Inputs[K]).K != StackValue::Unrelated)
        Result = StackValue::unknown();
  set(S, Op.Output, Result);
}

} // namespace neverd
