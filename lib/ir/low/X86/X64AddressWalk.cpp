//===- X64AddressWalk.cpp - Following an address over a body --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "X64AddressWalk.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/X86/X86F16CState.h"
#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/ir/low/LowAlignmentGuard.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <deque>
#include <iterator>
#include <map>
#include <utility>
#include <vector>

namespace neverd::x64_walk {

namespace {

bool joinWalkState(WalkState &Into, const WalkState &From, bool Widen) {
  bool Changed = joinStackState(Into.Values, From.Values, Widen);
  for (auto It = Into.Sure.begin(); It != Into.Sure.end();) {
    const auto Other = From.Sure.find(It->first);
    if (Other != From.Sure.end() && Other->second == It->second) {
      ++It;
      continue;
    }
    It = Into.Sure.erase(It);
    Changed = true;
  }
  for (size_t K = 0; K < kHomeSlots; ++K) {
    Changed |= (From.Held[K] & ~Into.Held[K]) != 0;
    Into.Held[K] |= From.Held[K];
    if (const StackValue Next = joinStack(Into.Saved[K], From.Saved[K]);
        Next != Into.Saved[K]) {
      Into.Saved[K] = Widen ? StackValue::unknown() : Next;
      Changed = true;
    }
  }
  return Changed;
}

} // namespace

bool walkable(CallRegisterBodyView F) {
  return !F.Blocks.empty() && lowBlocksShowEveryEntry(F) &&
         llvm::all_of(F.Blocks, [](const LowBlock &Block) {
           return Block.ExceptionalPreds.empty() &&
                  Block.ExceptionalSuccs.empty();
         });
}

bool walk(
    CallRegisterBodyView F, WalkState Entry, size_t &Work,
    llvm::function_ref<bool(const LowBlock &, size_t, WalkState &)> Step) {
  std::map<int, size_t> IndexOfId;
  for (const auto &[Index, Block] : llvm::enumerate(F.Blocks))
    if (!IndexOfId.emplace(Block.Id, Index).second)
      return false;
  std::vector<std::optional<WalkState>> At(F.Blocks.size());
  std::vector<unsigned> Visits(F.Blocks.size());
  At.front() = std::move(Entry);
  std::deque<size_t> Pending{0};
  while (!Pending.empty()) {
    const LowBlock &Block = F.Blocks[Pending.front()];
    WalkState S = *At[Pending.front()];
    Pending.pop_front();
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      if (++Work > limits::ir::kCallRegisterUnreadWork || !Step(Block, I, S))
        return false;
    for (const int Id : Block.Succs) {
      const auto Succ = IndexOfId.find(Id);
      if (Succ == IndexOfId.end())
        return false;
      std::optional<WalkState> &Next = At[Succ->second];
      if (!Next)
        Next = S;
      else if (!joinWalkState(*Next, S,
                              ++Visits[Succ->second] >
                                  limits::kMaxStackOffsetJoinVisits))
        continue;
      Pending.push_back(Succ->second);
    }
  }
  return llvm::all_of(At, [](const auto &State) { return State.has_value(); });
}

namespace {

/// Follow \p Op through the addresses values surely hold.
void trackSure(const LowOp &Op, StackState &Sure) {
  const auto Key = stackKeyOf(Op.Output);
  if (!Key)
    return;
  std::optional<int64_t> At;
  const auto Exact = [&](unsigned K) {
    return stackValueOf(Sure, Op.Inputs[K]).exact();
  };
  const auto Constant = [&](unsigned K) {
    return Op.Inputs[K].isConst() && Op.Inputs[K].Size == kPointerBytes;
  };
  int64_t Sum;
  if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
    At = Exact(0);
  } else if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2) {
    for (const unsigned K : {0u, 1u})
      if (const auto Base = Exact(K);
          Base && Constant(1 - K) &&
          !llvm::AddOverflow(*Base, int64_t(Op.Inputs[1 - K].Offset), Sum))
        At = Sum;
  } else if (Op.Opcode == NdOp::INT_SUB && Op.NumInputs == 2) {
    if (const auto Base = Exact(0);
        Base && Constant(1) &&
        !llvm::SubOverflow(*Base, int64_t(Op.Inputs[1].Offset), Sum))
      At = Sum;
  }
  if (At)
    Sure[*Key] = StackValue::at(*At);
  else
    Sure.erase(*Key);
}

} // namespace

std::optional<FloatingAccess> floatingAccess(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs <= 2 ||
      !Op.Inputs[0].isConst() ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None)
    return std::nullopt;
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  if (Op.Inputs[0].Offset != unsigned(Id))
    return std::nullopt;
  // The x87 context handle and instruction selector precede the address.
  if (Id == Intrinsic::X87ContextStep) {
    if (!x87ContextLowShapeIsValid(Op, Arch::X64))
      return std::nullopt;
    const auto Spec = x87ContextInstruction(Op.Inputs[2].Offset);
    if (!Spec || !Spec->MemoryBytes || Spec->ReadsMemory == Spec->WritesMemory)
      return std::nullopt;
    return FloatingAccess{3, Spec->MemoryBytes, Spec->WritesMemory};
  }
  if (!isX86FPStateMemoryIntrinsic(Id))
    return std::nullopt;
  const auto Shape = x86FPStateLowShape(Op, Arch::X64);
  if (!x86FPStateShapeIsValid(Id, Shape))
    return std::nullopt;
  if (Id == Intrinsic::X86F16CStoreState)
    return FloatingAccess{1, x86F16CStoreBytes(Shape.Control), true};
  if (const unsigned Bytes =
          x86FPStateMemoryBytes(Id, Shape.OutputSize, Shape.Control))
    return FloatingAccess{1, Bytes, false};
  return std::nullopt;
}

bool loadAbsorbed(const LowBlock &Block, size_t Load) {
  const NdVar &Value = Block.Ops[Load].Output;
  if (Block.Ops[Load].Opcode != NdOp::LOAD || !Value.isTemp())
    return false;
  bool Absorbed = false;
  for (size_t I = Load + 1; I < Block.Ops.size(); ++I) {
    const LowOp &Op = Block.Ops[I];
    if (llvm::any_of(llvm::ArrayRef(Op.Inputs, Op.NumInputs),
                     [&](const NdVar &In) { return sharesBytes(In, Value); })) {
      if (!lowAbsorbingConstant(Op))
        return false;
      Absorbed = true;
    }
    if (sharesBytes(Op.Output, Value))
      break;
  }
  return Absorbed;
}

bool AddressWalk::transfer(const LowBlock &Block, const LowOp &Op,
                           WalkState &S) {
  const va_t Target = Op.NumInputs && Op.Inputs[0].isConst()
                          ? va_t(Op.Inputs[0].Offset)
                          : InvalidVA;
  const bool Calls = Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
  const bool Named = Op.Opcode != NdOp::INDIR_CALL &&
                     Op.Opcode != NdOp::INDIR_BR && Target != InvalidVA;
  // A jump inside the body.
  if (Op.Opcode == NdOp::INDIR_BR ? !Block.Succs.empty()
                                  : !Calls && Named && Starts.count(Target))
    return true;
  // An address a direct call leaves in an argument register is passed again at
  // the next call: compilers know which registers a routine of the same image
  // writes.
  for (const auto &[Position, Register] : llvm::enumerate(Layout.Registers))
    if (const StackValue Address =
            stackValueOf(S.Values, NdVar::reg(Register, kPointerBytes));
        Address.K != StackValue::Unrelated &&
        !pass(Named ? Target : InvalidVA, unsigned(Position), Address, S))
      return false;
  if (!Calls)
    return true;
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X64);
  S.Values.erase({false, TRI.IntReturnReg});
  for (uint64_t Register = 0; Register < kX64GPRBytes;
       Register += kPointerBytes)
    if (!TRI.isCallPreserved(Register, kPointerBytes, BinaryFormat::COFF) &&
        Register != TRI.StackPointer)
      S.Sure.erase({false, Register});
  return true;
}

/// The home slot of the body itself that \p Address surely names, where the
/// walk follows another object.
std::optional<size_t> AddressWalk::ownHomeSlot(const NdVar &Address,
                                               const WalkState &S) const {
  const auto At =
      OwnFrame ? std::nullopt : stackValueOf(S.Sure, Address).exact();
  for (size_t K = 0; At && K < kHomeSlots; ++K)
    if (*At == homeSlot(K))
      return K;
  return std::nullopt;
}

/// Whether \p Store keeps a value in a home slot of the body itself, where a
/// later load finds the address it may be.  No address of a local leads there:
/// the return address lies between.
bool AddressWalk::save(const LowOp &Store, WalkState &S) const {
  if (Store.NumInputs != 2 ||
      Store.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto Slot = ownHomeSlot(Store.Inputs[0], S);
  if (!Slot || !wholeWord(Store.Inputs[1]))
    return false;
  S.Saved[*Slot] = stackValueOf(S.Values, Store.Inputs[1]);
  return true;
}

bool AddressWalk::changes(const LowOp &Op, uint64_t Register) const {
  if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
    return !Flow.probesStack(Op);
  return Op.Output.isReg() &&
         Op.Output.Offset / kPointerBytes == Register / kPointerBytes;
}

bool AddressWalk::step(const LowBlock &Block, size_t I, WalkState &S) {
  const LowOp &Op = Block.Ops[I];
  // A guard tests the address, not the bytes at it.
  if (isDefaultAddressAlignmentGuard(Op))
    return true;
  if (Flow.guard(Block, I, S.Values)) {
    trackSure(Op, S.Sure);
    return true;
  }
  const auto In = [&](unsigned K) {
    return K < Op.NumInputs ? stackValueOf(S.Values, Op.Inputs[K])
                            : StackValue{};
  };
  const auto Leaves = [&](unsigned K) {
    const StackValue Address = In(K);
    return Address.K == StackValue::Unrelated || escape(Address, S);
  };
  bool Followed = true;
  switch (Op.Opcode) {
  case NdOp::LOAD:
  case NdOp::ATOMIC_XCHG:
  case NdOp::ATOMIC_ADD:
  case NdOp::ATOMIC_CMPXCHG: {
    if (const StackValue Address = In(0);
        Address.K != StackValue::Unrelated &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      Followed = read(Block, I, Address, Op.Output.Size, S);
    // An atomic also stores its value operands.
    for (unsigned K = 1; Followed && K < Op.NumInputs; ++K)
      Followed = Leaves(K);
    const std::optional<size_t> Slot =
        Op.Opcode == NdOp::LOAD ? ownHomeSlot(Op.Inputs[0], S) : std::nullopt;
    Flow.set(S.Values, Op.Output, Slot ? S.Saved[*Slot] : StackValue{});
    break;
  }
  case NdOp::STORE:
    Followed = (save(Op, S) || Leaves(1)) && store(Block, Op, S);
    break;
  case NdOp::RETURN: {
    const StackValue Result = stackValueOf(
        S.Values,
        NdVar::reg(getTargetRegInfo(Arch::X64).IntReturnReg, kPointerBytes));
    Followed = Result.K == StackValue::Unrelated || returned(Result, S);
    break;
  }
  case NdOp::CALL:
  case NdOp::INDIR_CALL:
  case NdOp::BRANCH:
  case NdOp::COND_BR:
  case NdOp::INDIR_BR:
    return transfer(Block, Op, S);
  default: {
    if (Op.Opcode == NdOp::INTRINSIC || computesUntracked(Op)) {
      const auto Access = floatingAccess(Op);
      const bool Reads = Access && !Access->Writes;
      if (Reads && In(Access->Address).K != StackValue::Unrelated)
        Followed = read(Block, I, In(Access->Address), Access->Bytes, S);
      // Any other address may escape the walk.
      for (unsigned K = 0; Followed && K < Op.NumInputs; ++K)
        if (!Reads || K != Access->Address)
          Followed = Leaves(K);
    }
    if (!Flow.compute(Op, S.Values))
      Flow.obscure(Block, I, S.Values, &S.Sure);
    break;
  }
  }
  trackSure(Op, S.Sure);
  return Followed;
}

std::optional<IntegerArgumentLayout> homeSlotLayout(const BinaryImage &Img) {
  const IntegerArgumentLayout Layout =
      getTargetRegInfo(Img.Arch).integerArgumentLayout(Img.abiFormat());
  if (Img.Arch != Arch::X64 || Layout.CallStackBase <= 0 ||
      Layout.Registers.size() != kHomeSlots)
    return std::nullopt;
  return Layout;
}

WalkState bodyEntry() {
  WalkState Entry;
  Entry.Values =
      Entry.Sure = {{StackKey{false, getTargetRegInfo(Arch::X64).StackPointer},
                     StackValue::at(0)}};
  return Entry;
}

WalkState argumentEntry(uint64_t Register, bool ThroughHomes) {
  WalkState Entry;
  Entry.Values = {{StackKey{false, Register}, StackValue::at(0)}};
  if (ThroughHomes)
    Entry.Sure = bodyEntry().Sure;
  return Entry;
}

} // namespace neverd::x64_walk
