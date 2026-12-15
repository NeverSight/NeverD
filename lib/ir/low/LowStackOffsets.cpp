//===- LowStackOffsets.cpp - Stack pointer offsets in LowIR ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Offsets from a function's entry stack pointer, solved over its LowIR.
///
//===----------------------------------------------------------------------===//

#include "LowStackOffsets.h"

#include "X86/FrameEffects.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <iterator>

namespace neverd {

StackFrameModel::StackFrameModel(const BinaryImage &Image, va_t Function)
    : TRI(&getTargetRegInfo(Image.Arch)), Format(Image.abiFormat()),
      StackPointer{VnodeSpace::REG, TRI->StackPointer, TRI->PointerSize},
      Width(TRI->PointerSize), Img(&Image), Caller(Function) {}

namespace {

int64_t shiftBound(int64_t Bound, int64_t Delta) {
  if (Bound == kNoLowerBound || Bound == kNoUpperBound)
    return Bound;
  return Bound + Delta;
}

StackOffsetRange shiftRange(StackOffsetRange R, int64_t Delta) {
  return {R.Base, shiftBound(R.Lo, Delta), shiftBound(R.Hi, Delta)};
}

} // namespace

void transferStackOffsets(const StackFrameModel &M, const LowOp &Op,
                          StackOffsetState &S) {
  auto Forget = [&S](const NdVar &Out) {
    for (auto It = S.begin(); It != S.end();)
      It = It->first.Space == Out.Space &&
                   Out.Offset < It->first.Offset + It->first.Size &&
                   It->first.Offset < Out.Offset + Out.Size
               ? S.erase(It)
               : std::next(It);
  };
  if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
    const va_t Callee =
        Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst()
            ? Op.Inputs[0].Offset
            : InvalidVA;
    const CallRegisterContract Contract =
        callRegisterContractOf(*M.Img, M.Caller, Callee);
    const std::optional<uint64_t> Result =
        goCallResultRegister(*M.Img, Contract, Callee);
    auto Keeps = [&](const StackOffsetKey &Key) {
      return Contract == CallRegisterContract::Platform
                 ? M.TRI->isCallPreserved(Key.Offset, Key.Size, M.Format)
                 : goContractKeptBytes(*M.TRI, Contract, Key.Offset, Key.Size,
                                       Result) >= Key.Size;
    };
    for (auto It = S.begin(); It != S.end();)
      It = It->first.Space == VnodeSpace::REG &&
                   (Keeps(It->first) ||
                    (M.CallsKeepStackPointer && It->first == M.StackPointer))
               ? std::next(It)
               : S.erase(It);
    if (Op.Output.Size)
      Forget(Op.Output);
    return;
  }
  if (!Op.Output.Size)
    return;
  auto Known = [&S, &M](const NdVar &V) -> std::optional<StackOffsetRange> {
    if (V.Size != M.Width && !(M.Width == 4 && V.Size == 8 && V.isTemp()))
      return std::nullopt;
    auto It = S.find({V.Space, V.Offset, V.Size});
    if (It == S.end())
      return std::nullopt;
    return It->second;
  };
  std::optional<StackOffsetRange> Value;
  if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
      Op.Output.Size == Op.Inputs[0].Size &&
      (Op.Output.Size == M.Width ||
       (M.Width == 4 && Op.Output.Size == 8 && Op.Output.isTemp()))) {
    Value = Known(Op.Inputs[0]);
  } else if (M.Width == 4 && Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
             Op.Inputs[0].Size == 4 && Op.Output.isTemp() &&
             Op.Output.Size == 8) {
    // The i386 lifter widens a computed 32-bit address for LowIR memory
    // operations. Retain its coordinate without granting a 64-bit register
    // or arithmetic result the same identity.
    Value = Known(Op.Inputs[0]);
  } else if (M.Width == 4 && Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
             Op.Output.Size == 4 && Op.Inputs[0].isTemp() &&
             Op.Inputs[0].Size == 8 && Op.Inputs[1].isConst() &&
             Op.Inputs[1].Size == 4 && Op.Inputs[1].Offset == 0) {
    // LEA writes the low word of that same widened i386 address. Only
    // carriers originating in the zero extension above can supply a fact.
    Value = Known(Op.Inputs[0]);
  } else if (Op.Output.Size == M.Width &&
             (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
             Op.NumInputs == 2) {
    for (unsigned I = 0; I < 2 && !Value; ++I) {
      // `constant - offset` is not an offset.
      if (Op.Opcode == NdOp::INT_SUB && I != 0)
        break;
      const NdVar &C = Op.Inputs[1 - I];
      if (!C.isConst() || C.Size != M.Width)
        continue;
      const auto Base = Known(Op.Inputs[I]);
      const int64_t Delta = llvm::SignExtend64(C.Offset, M.Width * 8);
      if (Base && Delta > -limits::kMaxFrameSize &&
          Delta < limits::kMaxFrameSize)
        Value = shiftRange(*Base, Op.Opcode == NdOp::INT_ADD ? Delta : -Delta);
    }
  }
  // Any other full-width stack pointer is a base of its own.
  if (!Value && Op.Output.Space == M.StackPointer.Space &&
      Op.Output.Offset == M.StackPointer.Offset && Op.Output.Size == M.Width)
    Value = StackOffsetRange{(Op.Addr << 6 | (Op.Seq & 63)) + 1, 0, 0};
  Forget(Op.Output);
  if (Value)
    S[{Op.Output.Space, Op.Output.Offset, Op.Output.Size}] = *Value;
}

bool mayWriteOwnReturnSlot(const StackFrameModel &M, const LowOp &Op,
                           const StackOffsetState &State, int64_t Slot) {
  if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
    return true;
  LowMemoryOperandView Memory;
  if (Op.Opcode == NdOp::INTRINSIC) {
    if (isX86FrameReadIntrinsic(Op, M.TRI->TheArch))
      return false;
    Memory = x86FrameStateStore(Op, M.TRI->TheArch);
  } else {
    if (Op.Opcode != NdOp::STORE && Op.Opcode != NdOp::ATOMIC_XCHG &&
        Op.Opcode != NdOp::ATOMIC_ADD && Op.Opcode != NdOp::ATOMIC_CMPXCHG)
      return false;
    Memory = lowMemoryOperands(Op);
  }
  if (!Memory.Complete || !Memory.Address ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      (Memory.Address->Size != M.Width &&
       !(M.Width == 4 && Memory.Address->Size == 8 &&
         Memory.Address->isTemp())))
    return true;
  const auto Address = State.find(
      {Memory.Address->Space, Memory.Address->Offset, Memory.Address->Size});
  if (Address == State.end() || Address->second.Base != 0)
    return true;
  const auto &Range = Address->second;
  // Use subtraction on the bounded access width, not addition to an
  // unbounded/near-limit address. Half-width stores can still destroy a PC.
  return Range.Lo < Slot + M.Width &&
         Range.Hi > Slot - int64_t(Memory.AccessSize);
}

void solveStackOffsets(const StackFrameModel &M, const LowFunc &Func,
                       std::vector<std::optional<StackOffsetState>> &In,
                       const std::set<va_t> &Returns) {
  const size_t N = Func.Blocks.size();
  std::vector<unsigned> Joins(N, 0);
  std::vector<int> Work;
  for (size_t B = 0; B < N; ++B)
    if (In[B])
      Work.push_back(static_cast<int>(B));
  while (!Work.empty()) {
    const int B = Work.back();
    Work.pop_back();
    StackOffsetState Out = *In[B];
    for (const LowOp &Op : Func.Blocks[B].Ops)
      transferStackOffsets(M, Op, Out);
    if (!Func.Blocks[B].Ops.empty() &&
        Returns.count(Func.Blocks[B].Ops.back().Addr))
      continue;
    for (int S : Func.Blocks[B].Succs) {
      if (S < 0 || static_cast<size_t>(S) >= N)
        continue;
      if (!In[S]) {
        In[S] = Out;
        Work.push_back(S);
        continue;
      }
      const bool Widen = ++Joins[S] > limits::kStackOffsetWideningJoins;
      StackOffsetState Met;
      for (const auto &[K, Old] : *In[S]) {
        auto It = Out.find(K);
        if (It == Out.end() || It->second.Base != Old.Base)
          continue;
        StackOffsetRange R{Old.Base, std::min(Old.Lo, It->second.Lo),
                           std::max(Old.Hi, It->second.Hi)};
        if (Widen && R.Lo != Old.Lo)
          R.Lo = kNoLowerBound;
        if (Widen && R.Hi != Old.Hi)
          R.Hi = kNoUpperBound;
        Met.emplace(K, R);
      }
      if (Met != *In[S]) {
        In[S] = std::move(Met);
        Work.push_back(S);
      }
    }
  }
}

} // namespace neverd
