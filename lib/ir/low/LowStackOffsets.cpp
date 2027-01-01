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
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <iterator>

namespace neverd {

StackFrameModel::StackFrameModel(const BinaryImage &Image, va_t Function)
    : TRI(&getTargetRegInfo(Image.Arch)), Format(Image.abiFormat()),
      StackPointer{VnodeSpace::REG, TRI->StackPointer, TRI->PointerSize},
      Width(TRI->PointerSize), Img(&Image), Caller(Function) {}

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
      // A narrow nonnegative immediate has the same value under either
      // extension (e.g. AArch64 add x0, sp, #imm). Never extend a register
      // view or guess an ambiguous literal's sign. A relocated address
      // does not establish a displacement at any width.
      if (!C.isConst() || isAddressProvenance(C.Provenance) ||
          (C.Size != M.Width &&
           !(C.Size == 4 && M.Width == 8 && C.Offset <= INT32_MAX)))
        continue;
      const auto Base = Known(Op.Inputs[I]);
      const int64_t Delta = llvm::SignExtend64(C.Offset, M.Width * 8);
      if (Base && Delta > -limits::kMaxFrameSize &&
          Delta < limits::kMaxFrameSize)
        Value = Base->shifted(Op.Opcode == NdOp::INT_ADD ? Delta : -Delta);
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

namespace {

/// Use the same bound at each direct call. A recursive edge is harmless
/// only when a new invocation's arguments fit entirely below the current
/// return address. Every body, including recursive callees, must prove the
/// same property and return with its entry ESP.
bool withinStackArguments(const BinaryImage &Image, const LowFunc &F,
                          int64_t Bytes, size_t &Work,
                          std::vector<va_t> &Callees) {
  constexpr int64_t Word = sizeof(uint32_t);
  if (F.Blocks.empty() || F.Blocks.size() > Work || F.CalleePopBytes ||
      !F.FunctionTemporaries.empty() || !F.hasCompleteLiftCoverage() ||
      F.ExceptionMetadata || F.RegistrationStates ||
      F.Blocks.front().StartAddr != F.Entry ||
      Image.functionHasBytePatch(F.Entry))
    return false;
  StackFrameModel Model(Image, F.Entry);
  Model.CallsKeepStackPointer = true;
  // Only ESP and instruction-local temporaries may carry a stack address.
  // Any other load must have an absolute address, never an inherited
  // register that might point back into the caller's frame.
  constexpr uint64_t Absolute = 1;
  bool Returns = false;
  std::vector<std::optional<int64_t>> Tops(F.Blocks.size());
  std::vector<int> Pending{0};
  Tops[0] = 0;
  while (!Pending.empty()) {
    const int Id = Pending.back();
    Pending.pop_back();
    const LowBlock &Block = F.Blocks[Id];
    if (Block.Id != Id || Block.Ops.empty() ||
        !Block.ExceptionalSuccs.empty() || !Block.ExceptionalPreds.empty() ||
        (Block.Succs.empty() != (Block.Ops.back().Opcode == NdOp::RETURN)))
      return false;
    int64_t SP = *Tops[Id];
    StackOffsetState State;
    va_t Instruction = InvalidVA;
    for (const LowOp &Op : Block.Ops) {
      if (!Work-- || Op.Addr == InvalidVA ||
          Op.NumInputs > std::size(Op.Inputs) ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
      if (Instruction != Op.Addr) {
        State = {{Model.StackPointer, {0, SP, SP}}};
        Instruction = Op.Addr;
      }
      const bool Load = Op.Opcode == NdOp::LOAD;
      const bool Store = Op.Opcode == NdOp::STORE;
      if (Load || Store) {
        const auto Mem = lowMemoryOperands(Op);
        if (!Mem.Complete || !Mem.AccessSize || Op.NumInputs != (Load ? 1 : 2))
          return false;
        const auto &V = *Mem.Address;
        const auto It = State.find({V.Space, V.Offset, V.Size});
        if (It == State.end()) {
          if (Load && !V.isConst())
            return false;
        } else if (!It->second.Base) {
          const auto Offset = It->second.Lo;
          if (It->second.Hi != Offset || Offset < SP ||
              (Offset > -int64_t(Mem.AccessSize) &&
               (Offset < Word || Offset > Word + Bytes - Mem.AccessSize)))
            return false;
        }
      } else if (Op.Opcode == NdOp::CALL) {
        if (Op.NumInputs != 1 || !Op.Inputs[0].isConst() || SP > -Bytes)
          return false;
        Callees.push_back(Op.Inputs[0].Offset);
      } else if (Op.Opcode == NdOp::RETURN) {
        if (SP || &Op != &Block.Ops.back())
          return false;
        Returns = true;
      } else if (opcodeMayRaise(Op.Opcode) || Op.Opcode == NdOp::INDIR_BR) {
        return false;
      }
      const StackOffsetKey Out{Op.Output.Space, Op.Output.Offset,
                               Op.Output.Size};
      for (unsigned I = Load || Store; I < Op.NumInputs; ++I) {
        const auto &V = Op.Inputs[I];
        const auto It = State.find({V.Space, V.Offset, V.Size});
        if (It != State.end() && !It->second.Base && !Op.Output.isTemp() &&
            Out != Model.StackPointer &&
            !(Op.Output.isReg() && Model.TRI->isFlag(Out.Offset, Out.Size)))
          return false;
      }
      transferStackOffsets(Model, Op, State);
      if (Op.Output.isReg() && Op.Output.Offset == Model.StackPointer.Offset) {
        auto It = State.find(Model.StackPointer);
        if (It == State.end() || It->second.Base ||
            It->second.Lo != It->second.Hi || It->second.Lo > 0 ||
            It->second.Lo < -limits::kMaxFrameSize)
          return false;
        SP = It->second.Lo;
      }
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0].isConst() && Op.Inputs[0].Size == Word &&
          Op.Output.isTemp() && Op.Output.Size == Word)
        State[Out] = {Absolute, 0, 0};
    }
    for (int Next : Block.Succs) {
      if (!Work-- || Next < 0 || static_cast<size_t>(Next) >= Tops.size())
        return false;
      if (!Tops[Next]) {
        Tops[Next] = SP;
        Pending.push_back(Next);
      } else if (*Tops[Next] != SP) {
        return false;
      }
    }
  }
  return Returns && llvm::all_of(Tops, [](auto V) { return V.has_value(); });
}

} // namespace

bool usesOnlyStackArguments(const BinaryImage &Image,
                            const std::map<va_t, const LowFunc *> &Bodies,
                            va_t Target, int64_t ArgumentBytes) {
  if (Image.Arch != Arch::X86 || ArgumentBytes < int64_t(sizeof(uint32_t)) ||
      ArgumentBytes > limits::kMaxFrameSize || ArgumentBytes % sizeof(uint32_t))
    return false;
  size_t Work = limits::kMaxCallSetupStackProofWork;
  std::vector<va_t> Pending{Target};
  std::set<va_t> Seen;
  while (!Pending.empty()) {
    const auto At = Pending.back();
    Pending.pop_back();
    if (!Seen.insert(At).second)
      continue;
    const auto It = Bodies.find(At);
    if (It == Bodies.end() || !It->second || It->second->Entry != At ||
        !withinStackArguments(Image, *It->second, ArgumentBytes, Work, Pending))
      return false;
  }
  return true;
}

bool initializesFirstStackPointee(const BinaryImage &Image, const LowFunc &F,
                                  int64_t ArgumentBytes) {
  constexpr int64_t Word = sizeof(uint32_t);
  if (Image.Arch != Arch::X86 || ArgumentBytes < Word ||
      ArgumentBytes > limits::kMaxFrameSize || ArgumentBytes % Word ||
      F.Blocks.empty() || !F.hasCompleteLiftCoverage() || F.ExceptionMetadata ||
      F.RegistrationStates || Image.functionHasBytePatch(F.Entry))
    return false;
  const LowBlock &Entry = F.Blocks.front();
  if (Entry.StartAddr != F.Entry || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty() || !Entry.ExceptionalSuccs.empty())
    return false;

  // Keep the address loaded from [entry ESP + 4] on its own base. Every
  // other load must stay inside the argument area. A read through *any*
  // other pointer, even a second parameter, could observe the old word.
  constexpr uint64_t Pointee = 1;
  const StackFrameModel Model(Image, F.Entry);
  StackOffsetState State{{Model.StackPointer, {}}};
  va_t Instruction = InvalidVA;
  size_t Remaining = limits::kMaxCallSetupStackProofWork;
  for (const LowOp &Op : Entry.Ops) {
    if (!Remaining-- || Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        (Op.Output.isReg() && Op.Output.Offset == Model.StackPointer.Offset))
      return false;
    if (Instruction != Op.Addr) {
      std::erase_if(State, [](const auto &Item) {
        return Item.first.Space == VnodeSpace::TEMP;
      });
      Instruction = Op.Addr;
    }
    bool First = false;
    if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
      if (Op.NumInputs != (Op.Opcode == NdOp::LOAD ? 1 : 2))
        return false;
      const auto Mem = lowMemoryOperands(Op);
      if (!Mem.Complete || !Mem.AccessSize)
        return false;
      const NdVar &V = *Mem.Address;
      const auto It = State.find({V.Space, V.Offset, V.Size});
      if (It == State.end() || It->second.Lo != It->second.Hi)
        return false;
      const auto [Base, Offset, End] = It->second;
      if (Op.Opcode == NdOp::STORE)
        return Base == Pointee && !Offset && Mem.AccessSize == Word;
      if (Base || Offset < Word || End > Word + ArgumentBytes - Mem.AccessSize)
        return false;
      First = Offset == Word && Mem.AccessSize == Word;
    } else if (opcodeMayRaise(Op.Opcode) || Op.Opcode == NdOp::BRANCH ||
               Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::RETURN) {
      return false;
    }
    transferStackOffsets(Model, Op, State);
    if (First)
      State[{Op.Output.Space, Op.Output.Offset, Op.Output.Size}] = {Pointee, 0,
                                                                    0};
  }
  return false;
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
        StackOffsetRange R = Old;
        R.include(It->second, Widen);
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
