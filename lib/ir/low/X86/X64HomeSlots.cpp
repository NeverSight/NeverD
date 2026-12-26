//===- X64HomeSlots.cpp - Reads of homed register arguments ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/X86/X64HomeSlots.h"

#include "../ArgumentRegisterOrigins.h"
#include "../StackAddressFlow.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X86FPState.h"
#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/ir/low/LowAlignmentGuard.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <array>
#include <deque>
#include <iterator>
#include <optional>
#include <set>
#include <tuple>

namespace neverd {

namespace {

constexpr int64_t kPointerBytes = 8;
constexpr size_t kHomeSlots = 4;

/// What a walk knows at one point of a body.
struct WalkState {
  /// The addresses values may hold.
  StackState Values;
  /// Those they hold on every way here, each at one offset.
  StackState Sure;
  /// The bytes of each home slot that may still hold the register the first
  /// block stored there.
  std::array<uint8_t, kHomeSlots> Held{};
  /// Code this body does not show may read the slots from here on.
  bool Escaped = false;
};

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
  }
  Changed |= From.Escaped && !Into.Escaped;
  Into.Escaped |= From.Escaped;
  return Changed;
}

/// Whether a walk from the entry of \p F meets every way through it.
bool walkable(CallRegisterBodyView F) {
  return !F.Blocks.empty() && lowBlocksShowEveryEntry(F) &&
         llvm::all_of(F.Blocks, [](const LowBlock &Block) {
           return Block.ExceptionalPreds.empty() &&
                  Block.ExceptionalSuccs.empty();
         });
}

/// Run \p Step over the operations of \p F, from \p Entry on, until what each
/// block is entered with settles, and count them in \p Work.  False where
/// \p Step gives up, a block stays unreached or the work limit ends it.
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
  if (At && wholeWord(Op.Output))
    Sure[*Key] = StackValue::at(*At);
  else
    Sure.erase(*Key);
}

/// The bytes a floating-point memory form reads at the address its second
/// input holds (`addsd xmm1, [rsp+8]`), where \p Op is one.
std::optional<unsigned> floatingReadBytes(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs <= 2 ||
      !Op.Inputs[0].isConst() || !Op.Inputs[2].isConst() ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None)
    return std::nullopt;
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].Offset);
  if (Op.Inputs[0].Offset != unsigned(Id) || !isX86FPStateMemoryIntrinsic(Id) ||
      Id == Intrinsic::X86F16CStoreState)
    return std::nullopt;
  const unsigned Bytes = x86FPStateMemoryBytes(
      Id, Op.Output.Size, static_cast<unsigned>(Op.Inputs[2].Offset));
  return Bytes ? std::optional(Bytes) : std::nullopt;
}

/// Whether the value the load at \p Load of \p Block takes is read only where
/// a constant absorbs it (`and dword [m], 0` stores 0 whatever lay there).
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

/// What the walks of both sides do with an operation: a client says what a
/// read of memory, an address that leaves the followed values, a store and a
/// call mean to it.  Each hook returns false to give the walk up.
class AddressWalk {
public:
  AddressWalk(CallRegisterBodyView F, const IntegerArgumentLayout &Layout,
              std::optional<StackKey> Kept)
      : Layout(Layout), Flow(F, Kept) {
    for (const LowBlock &Block : F.Blocks)
      Starts.insert(Block.StartAddr);
  }
  virtual ~AddressWalk() = default;

  bool step(const LowBlock &Block, size_t I, WalkState &S);

protected:
  virtual bool read(const LowBlock &Block, size_t I, const StackValue &Address,
                    unsigned Bytes, WalkState &S) = 0;
  /// An address goes where the walk does not follow it.
  virtual bool escape(const StackValue &Address, WalkState &S) = 0;
  virtual bool store(const LowBlock &Block, const LowOp &Op, WalkState &S) = 0;
  /// \p Address is the argument at \p Position of a call of \p Callee, or of
  /// code no one names (InvalidVA).
  virtual bool pass(va_t Callee, unsigned Position, const StackValue &Address,
                    WalkState &S) = 0;

  const IntegerArgumentLayout &Layout;

private:
  bool transfer(const LowBlock &Block, const LowOp &Op, WalkState &S);

  StackAddressFlow Flow;
  std::set<va_t> Starts;
};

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

bool AddressWalk::step(const LowBlock &Block, size_t I, WalkState &S) {
  const LowOp &Op = Block.Ops[I];
  // A guard tests the address, not the bytes at it.
  if (isDefaultAddressAlignmentGuard(Op))
    return true;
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
  case NdOp::ATOMIC_CMPXCHG:
    if (const StackValue Address = In(0);
        Address.K != StackValue::Unrelated &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
      Followed = read(Block, I, Address, Op.Output.Size, S);
    // An atomic also stores its value operands.
    for (unsigned K = 1; Followed && K < Op.NumInputs; ++K)
      Followed = Leaves(K);
    Flow.set(S.Values, Op.Output, {});
    break;
  case NdOp::STORE:
    Followed = Leaves(1) && store(Block, Op, S);
    break;
  case NdOp::RETURN: {
    const StackValue Result = stackValueOf(
        S.Values,
        NdVar::reg(getTargetRegInfo(Arch::X64).IntReturnReg, kPointerBytes));
    Followed = Result.K == StackValue::Unrelated || escape(Result, S);
    for (unsigned K = 0; Followed && K < Op.NumInputs; ++K)
      Followed = Leaves(K);
    break;
  }
  case NdOp::CALL:
  case NdOp::INDIR_CALL:
  case NdOp::BRANCH:
  case NdOp::COND_BR:
  case NdOp::INDIR_BR:
    return transfer(Block, Op, S);
  default: {
    const std::optional<unsigned> Floating = floatingReadBytes(Op);
    if (Floating && In(1).K != StackValue::Unrelated)
      Followed = read(Block, I, In(1), *Floating, S);
    // An intrinsic may read through an address, and a vector register or a
    // wider value may carry one along.
    if (Op.Opcode == NdOp::INTRINSIC ||
        (Op.Output.Size >= kPointerBytes && !stackKeyOf(Op.Output)))
      for (unsigned K = Floating ? 2 : 0; Followed && K < Op.NumInputs; ++K)
        Followed = Leaves(K);
    if (!Flow.compute(Op, S.Values))
      Flow.obscure(Op, S.Values);
    break;
  }
  }
  trackSure(Op, S.Sure);
  return Followed;
}

/// Whether the argument register \p Position still holds what the function was
/// entered with where \p Store of its first block runs.
bool holdsIncoming(const LowBlock &First, const LowOp &Store, size_t Position,
                   const IntegerArgumentLayout &Layout) {
  for (const LowOp &Op : First.Ops) {
    if (&Op == &Store)
      return true;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Output.isReg() && Op.Output.Offset / kPointerBytes ==
                                  Layout.Registers[Position] / kPointerBytes))
      return false;
  }
  return false;
}

int64_t homeSlot(size_t Position) {
  return kPointerBytes * (int64_t(Position) + 1);
}

/// The body whose first block stores its argument registers.
class HomeSpillWalk final : public AddressWalk {
public:
  /// \p OwnValuesFrom tells whether the body holds values of its own from the
  /// home slot of an argument on (x64HoldsOwnValues).
  HomeSpillWalk(CallRegisterBodyView F, const IntegerArgumentLayout &Layout,
                llvm::function_ref<bool(size_t)> OwnValuesFrom)
      : AddressWalk(F, Layout,
                    StackKey{false, getTargetRegInfo(Arch::X64).StackPointer}),
        OwnValuesFrom(OwnValuesFrom), First(F.Blocks.data()) {}

  std::array<std::optional<X64HomeSpill>, kHomeSlots> Spills;
  /// Whether the body stores a value of its own in the slot.
  std::array<bool, kHomeSlots> Own{};

private:
  void observe(size_t K, WalkState &S) {
    if (S.Held[K] && Spills[K])
      Spills[K]->Read = true;
  }
  void observeAll(WalkState &S) {
    for (size_t K = 0; K < kHomeSlots; ++K)
      observe(K, S);
    S.Escaped = true;
  }

  /// \p Callee, or code out of sight, has the address \p At of the caller's
  /// argument area from here on.  Such an address leads to the object there
  /// alone, but for a va_list, which steps up from the slot it starts at.
  void handOn(va_t Callee, unsigned Position, int64_t At, const WalkState &S) {
    for (size_t K = 0; K < kHomeSlots; ++K) {
      if (!S.Held[K] || !Spills[K])
        continue;
      const bool Below = At < homeSlot(K);
      const bool Beside =
          Below ? OwnValuesFrom(size_t((At - homeSlot(0)) / kPointerBytes))
                : At >= homeSlot(K) + kPointerBytes;
      if (!Beside && S.Held[K] == Whole[K])
        Spills[K]->Local = false;
      const AddressedSlotRead Reader{
          Callee, uint8_t(Position),
          homeSlot(K) + llvm::countr_zero(S.Held[K]) - At,
          homeSlot(K) + int64_t(llvm::bit_width(S.Held[K])) - At, Beside};
      if (!llvm::is_contained(Spills[K]->Readers, Reader))
        Spills[K]->Readers.push_back(Reader);
    }
  }

  bool read(const LowBlock &Block, size_t I, const StackValue &Address,
            unsigned Bytes, WalkState &S) override {
    if (Address.K == StackValue::Unknown) {
      observeAll(S);
      return true;
    }
    int64_t End;
    if (llvm::AddOverflow(Address.Hi, int64_t(std::max(Bytes, 1u)), End)) {
      observeAll(S);
      return true;
    }
    for (size_t K = 0; K < kHomeSlots; ++K)
      for (unsigned Byte = 0; Byte < kPointerBytes; ++Byte)
        if (((S.Held[K] >> Byte) & 1) && Address.Lo <= homeSlot(K) + Byte &&
            homeSlot(K) + Byte < End && !loadAbsorbed(Block, I)) {
          observe(K, S);
          break;
        }
    return true;
  }

  bool escape(const StackValue &Address, WalkState &S) override {
    if (Address.K == StackValue::Range && Address.Hi < kPointerBytes)
      return true;
    if (const auto At = Address.exact()) {
      handOn(InvalidVA, 0, *At, S);
      S.Escaped = true;
    } else {
      observeAll(S);
    }
    return true;
  }

  bool pass(va_t Callee, unsigned Position, const StackValue &Address,
            WalkState &S) override {
    const auto At = Address.exact();
    if (Callee == InvalidVA || !At || *At < kPointerBytes)
      return escape(Address, S);
    handOn(Callee, Position, *At, S);
    return true;
  }

  bool store(const LowBlock &Block, const LowOp &Op, WalkState &S) override {
    const bool Entry = &Block == First;
    const auto At = stackValueOf(S.Sure, Op.Inputs[0]).exact();
    if (!At || Op.NumInputs != 2 ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return true;
    const NdVar &Value = Op.Inputs[1];
    for (size_t K = 0; K < kHomeSlots; ++K) {
      for (unsigned Byte = 0; Byte < kPointerBytes; ++Byte)
        if (*At <= homeSlot(K) + Byte && homeSlot(K) + Byte - *At < Value.Size)
          S.Held[K] &= uint8_t(~(1u << Byte));
      if (!Entry || *At != homeSlot(K) || !Value.isReg() || !Value.Size ||
          Value.Size > kPointerBytes || Value.Offset != Layout.Registers[K] ||
          !holdsIncoming(Block, Op, K, Layout)) {
        Own[K] |= *At < homeSlot(K) + kPointerBytes &&
                  homeSlot(K) < *At + int64_t(Value.Size);
        continue;
      }
      // A second store of the register tells nothing of which one is read.
      const bool Again = Spills[K].has_value();
      Spills[K] = X64HomeSpill{
          K, size_t(&Op - Block.Ops.data()), Again || S.Escaped, {}, true};
      S.Held[K] = Whole[K] = uint8_t(0xFFu >> (kPointerBytes - Value.Size));
    }
    return true;
  }

  llvm::function_ref<bool(size_t)> OwnValuesFrom;
  const LowBlock *First;
  /// The bytes of each slot its spill stores.
  std::array<uint8_t, kHomeSlots> Whole{};
};

/// The operations of a body that use the home slots from one argument on, and
/// the words behind them, as no variadic body does (x64HoldsOwnValues).
class OwnValueWalk final : public AddressWalk {
public:
  OwnValueWalk(CallRegisterBodyView F, const IntegerArgumentLayout &Layout,
               size_t First)
      : AddressWalk(F, Layout,
                    StackKey{false, getTargetRegInfo(Arch::X64).StackPointer}),
        Entry(F.Blocks.data()), Lowest(homeSlot(First)) {}

  std::set<const LowOp *> Found;

private:
  /// A loop steps a va_list over these slots, so an operation counts only
  /// where every way there gives it the same address: its last visit decides.
  void note(const LowOp &Op, bool Own) {
    if (Own)
      Found.insert(&Op);
    else
      Found.erase(&Op);
  }

  bool read(const LowBlock &Block, size_t I, const StackValue &, unsigned,
            WalkState &S) override {
    const LowOp &Op = Block.Ops[I];
    const auto At = Op.Opcode == NdOp::LOAD
                        ? stackValueOf(S.Sure, Op.Inputs[0]).exact()
                        : std::nullopt;
    note(Op, At && *At >= Layout.EntryStackBase);
    return true;
  }
  bool escape(const StackValue &, WalkState &) override { return true; }
  bool pass(va_t, unsigned, const StackValue &, WalkState &) override {
    return true;
  }
  bool store(const LowBlock &Block, const LowOp &Op, WalkState &S) override {
    const auto At = stackValueOf(S.Sure, Op.Inputs[0]).exact();
    const NdVar &Value = Op.Inputs[1];
    const auto IsSpill = [&] {
      if (&Block != Entry || !Value.isReg())
        return false;
      const auto Register = llvm::find(Layout.Registers, Value.Offset);
      const size_t K = size_t(Register - Layout.Registers.begin());
      return Register != Layout.Registers.end() && *At == homeSlot(K) &&
             holdsIncoming(Block, Op, K, Layout);
    };
    note(Op, At && *At >= Lowest && !IsSpill());
    return true;
  }

  const LowBlock *Entry;
  const int64_t Lowest;
};

/// The integer arguments of the Windows x64 convention, where \p Img has it.
std::optional<IntegerArgumentLayout> homeSlotLayout(const BinaryImage &Img) {
  const IntegerArgumentLayout Layout =
      getTargetRegInfo(Img.Arch).integerArgumentLayout(Img.abiFormat());
  if (Img.Arch != Arch::X64 || Layout.CallStackBase <= 0 ||
      Layout.Registers.size() != kHomeSlots)
    return std::nullopt;
  return Layout;
}

/// What a body is entered with: nothing but its stack pointer is an address of
/// its frame.
WalkState bodyEntry() {
  WalkState Entry;
  Entry.Values =
      Entry.Sure = {{StackKey{false, getTargetRegInfo(Arch::X64).StackPointer},
                     StackValue::at(0)}};
  return Entry;
}

} // namespace

bool x64HoldsOwnValues(const BinaryImage &Img, CallRegisterBodyView F,
                       size_t First) {
  const auto Layout = homeSlotLayout(Img);
  if (!Layout || F.Blocks.empty())
    return false;
  OwnValueWalk Walk(F, *Layout, First);
  size_t Work = 0;
  // What the walk finds holds without the blocks only a handler enters, which
  // it does not reach.
  (void)walk(F, bodyEntry(), Work,
             [&](const LowBlock &Block, size_t I, WalkState &S) {
               return Walk.step(Block, I, S);
             });
  return Work <= limits::ir::kCallRegisterUnreadWork && !Walk.Found.empty();
}

std::vector<X64HomeSpill> x64HomeSpills(const BinaryImage &Img,
                                        CallRegisterBodyView F) {
  const auto Layout = homeSlotLayout(Img);
  if (!Layout || !walkable(F) || !F.Blocks.front().Preds.empty())
    return {};
  std::array<std::optional<bool>, kHomeSlots> OwnValues;
  const auto OwnValuesFrom = [&](size_t First) {
    std::optional<bool> &Known = OwnValues[First];
    if (!Known)
      Known = x64HoldsOwnValues(Img, F, First);
    return *Known;
  };
  HomeSpillWalk Walk(F, *Layout, OwnValuesFrom);
  size_t Work = 0;
  if (!walk(F, bodyEntry(), Work,
            [&](const LowBlock &Block, size_t I, WalkState &S) {
              return Walk.step(Block, I, S);
            }))
    return {};
  std::vector<X64HomeSpill> Spills;
  for (const auto &[K, Spill] : llvm::enumerate(Walk.Spills)) {
    if (!Spill)
      continue;
    // MSVC homes a register for a local in its slot.  Without one, the body
    // takes the argument and its address, if only to find the variadic ones.
    if (!Walk.Own[K]) {
      Spill->Local = false;
      for (AddressedSlotRead &Reader : Spill->Readers)
        Reader.Beside = false;
    }
    Spills.push_back(std::move(*Spill));
  }
  return Spills;
}

namespace {

/// The body of a routine handed the address.
class ArgumentReadWalk final : public AddressWalk {
public:
  using AddressWalk::AddressWalk;

  struct Passed {
    va_t Callee;
    unsigned Position;
    int64_t Distance;
    bool operator==(const Passed &) const = default;
  };
  using Range = X64ArgumentReads::Range;
  std::vector<Range> Bytes;
  std::vector<Passed> Forwards;

private:
  bool read(const LowBlock &Block, size_t I, const StackValue &Address,
            unsigned Size, WalkState &) override {
    int64_t End;
    if (Address.K != StackValue::Range ||
        llvm::AddOverflow(Address.Hi, int64_t(std::max(Size, 1u)), End))
      return false;
    if (const Range Read{Address.Lo, End, Address.exact().has_value()};
        !loadAbsorbed(Block, I) && !llvm::is_contained(Bytes, Read))
      Bytes.push_back(Read);
    return true;
  }
  bool escape(const StackValue &, WalkState &) override { return false; }
  bool store(const LowBlock &, const LowOp &, WalkState &) override {
    return true;
  }
  bool pass(va_t Callee, unsigned Position, const StackValue &Address,
            WalkState &) override {
    const auto Distance = Address.exact();
    if (Callee == InvalidVA || !Distance)
      return false;
    if (const Passed Forward{Callee, Position, *Distance};
        !llvm::is_contained(Forwards, Forward))
      Forwards.push_back(Forward);
    return true;
  }
};

} // namespace

X64ArgumentReads::Reads X64ArgumentReads::scan(CallRegisterBodyView F,
                                               unsigned Position) const {
  Reads Result;
  const IntegerArgumentLayout Layout =
      getTargetRegInfo(Img.Arch).integerArgumentLayout(Img.abiFormat());
  if (Position >= Layout.Registers.size() || !walkable(F))
    return Result;
  ArgumentReadWalk Walk(F, Layout, std::nullopt);
  WalkState Entry;
  Entry.Values = {
      {StackKey{false, Layout.Registers[Position]}, StackValue::at(0)}};
  Result.Bounded = walk(F, std::move(Entry), Result.Work,
                        [&](const LowBlock &Block, size_t I, WalkState &S) {
                          return Walk.step(Block, I, S);
                        });
  Result.Bytes = std::move(Walk.Bytes);
  for (const ArgumentReadWalk::Passed &Forward : Walk.Forwards)
    Result.Forwards.push_back(
        {Forward.Callee, Forward.Position, Forward.Distance});
  return Result;
}

const X64ArgumentReads::Reads &X64ArgumentReads::readsOf(va_t Entry,
                                                         unsigned Position) {
  const auto [At, New] = Known.try_emplace({Entry, Position});
  if (New)
    VisitBody(Entry,
              [&](CallRegisterBodyView F) { At->second = scan(F, Position); });
  return At->second;
}

X64ArgumentReads::Use X64ArgumentReads::use(const AddressedSlotRead &Slot) {
  if (Slot.Callee == InvalidVA)
    return Use::Unknown;
  std::vector<Reads::Forward> Holders{{Slot.Callee, Slot.Position, 0}};
  std::set<std::tuple<va_t, unsigned, int64_t>> Seen;
  size_t Work = 0;
  bool Bounded = true;
  for (size_t I = 0; I < Holders.size(); ++I) {
    const Reads::Forward Holder = Holders[I];
    const Reads &Body = readsOf(Holder.Callee, Holder.Position);
    Work += Body.Work + 1;
    if (Work > limits::ir::kCallRegisterUnreadWork)
      return Use::Unknown;
    Bounded &= Body.Bounded;
    for (const Range &Read : Body.Bytes) {
      int64_t Begin, End;
      if (llvm::AddOverflow(Holder.Distance, Read.Begin, Begin) ||
          llvm::AddOverflow(Holder.Distance, Read.End, End))
        return Use::Read;
      if (Begin >= Slot.End || Slot.Begin >= End)
        continue;
      if (Read.Exact || !Slot.Beside)
        return Use::Read;
      Bounded = false;
    }
    for (Reads::Forward Next : Body.Forwards) {
      if (llvm::AddOverflow(Holder.Distance, Next.Distance, Next.Distance))
        return Use::Read;
      if (Seen.emplace(Next.Callee, Next.Position, Next.Distance).second)
        Holders.push_back(Next);
    }
  }
  return Bounded ? Use::Unread : Use::Unknown;
}

namespace {

/// What the routines of a program leave in the argument registers where they
/// call each other.
class ArgumentRegisterCalls {
public:
  explicit ArgumentRegisterCalls(const LocalRegisterEffectRefs &Effects)
      : Effects(Effects) {
    for (const uint64_t Register :
         getTargetRegInfo(Arch::X64)
             .integerArgumentLayout(BinaryFormat::COFF)
             .Registers)
      Families.push_back(*gprFamilyOf(Arch::X64, Register));
  }

  /// Whether some call enters \p Entry with nothing in the argument register
  /// of \p Family but what an earlier call left there, on one way to it at
  /// least: a caller that means to pass what it was entered with keeps it
  /// across that call and sets the register again.  One that hands the
  /// register on as it was entered with it answers by its own callers.
  bool leaveUnset(va_t Entry, unsigned Family) {
    const size_t K = size_t(llvm::find(Families, Family) - Families.begin());
    if (K == Families.size())
      return false;
    std::set<va_t> Seen{Entry};
    std::vector<va_t> Work{Entry};
    while (!Work.empty()) {
      const va_t Callee = Work.back();
      Work.pop_back();
      for (const va_t Caller : callersOf(Callee))
        for (const auto &[Called, Origins] : callsOf(Caller)) {
          if (Called != Callee)
            continue;
          if ((Origins[K] & CallLeftover) && !(Origins[K] & SetValue))
            return true;
          if (Origins[K] == EntryValue && Seen.insert(Caller).second)
            Work.push_back(Caller);
        }
    }
    return false;
  }

private:
  llvm::ArrayRef<va_t> callersOf(va_t Entry) {
    if (Callers.empty())
      for (const auto &[Caller, Effect] : Effects)
        if (!Effect->Incomplete)
          for (const RegisterBlock &Block : Effect->Blocks)
            for (const RegisterStep &Step : Block.Steps)
              if (Step.Callee != InvalidVA)
                if (std::vector<va_t> &Known = Callers[Step.Callee];
                    Known.empty() || Known.back() != Caller)
                  Known.push_back(Caller);
    const auto Known = Callers.find(Entry);
    return Known == Callers.end() ? llvm::ArrayRef<va_t>()
                                  : llvm::ArrayRef<va_t>(Known->second);
  }

  using Call = std::pair<va_t, ArgumentOrigins>;
  const std::vector<Call> &callsOf(va_t Caller) {
    const auto [At, New] = Calls.try_emplace(Caller);
    if (New)
      visitArgumentOrigins(
          Effects.at(Caller)->Blocks, Families,
          [&](const RegisterStep &Step) { return changedBy(Step); },
          [&](const RegisterStep &Step, const ArgumentOrigins &Origins) {
            if (Step.Callee != InvalidVA)
              At->second.emplace_back(Step.Callee, Origins);
          });
    return At->second;
  }

  /// The registers a call may change.  A compiler that sees a routine's body
  /// keeps a value across its call in a register the routine leaves alone.
  GPRFamilyMask changedBy(const RegisterStep &Step) {
    constexpr GPRFamilyMask All = ~GPRFamilyMask{0};
    if (Step.Callee == InvalidVA)
      return All;
    const auto [At, New] = Changed.try_emplace(Step.Callee, 0);
    if (!New)
      return At->second;
    std::set<va_t> Seen{Step.Callee};
    std::vector<va_t> Work{Step.Callee};
    while (!Work.empty()) {
      const auto Routine = Effects.find(Work.back());
      Work.pop_back();
      if (Routine == Effects.end() || Routine->second->Unknown ||
          Routine->second->Incomplete || Routine->second->CallsFixedContract)
        return At->second = All;
      At->second |= Routine->second->Writes;
      for (const va_t Callee : Routine->second->Callees)
        if (Seen.insert(Callee).second)
          Work.push_back(Callee);
    }
    return At->second;
  }

  const LocalRegisterEffectRefs &Effects;
  llvm::SmallVector<unsigned, kHomeSlots> Families;
  std::map<va_t, std::vector<va_t>> Callers;
  std::map<va_t, std::vector<Call>> Calls;
  std::map<va_t, GPRFamilyMask> Changed;
};

} // namespace

std::map<va_t, LocalRegisterEffect>
settleX64HomeSpills(const LocalRegisterEffectRefs &Effects,
                    X64ArgumentReads &Reads) {
  using Use = X64ArgumentReads::Use;
  std::map<va_t, LocalRegisterEffect> Settled;
  ArgumentRegisterCalls Calls(Effects);
  for (const auto &[Entry, Effect] : Effects) {
    LocalRegisterEffect *Changed = nullptr;
    for (size_t I = 0; I < Effect->SlotReads.size(); ++I) {
      const StackSlotArgumentRead &Slot = Effect->SlotReads[I];
      std::vector<AddressedSlotRead> Left;
      bool Read = false;
      for (const AddressedSlotRead &Reader : Slot.Readers) {
        const Use Does = Reads.use(Reader);
        Read |= Does == Use::Read;
        if (Does == Use::Read || (Does == Use::Unknown && !Reader.Beside))
          Left.push_back(Reader);
      }
      const bool Unset = !Left.empty() && !Read && Slot.Local &&
                         Calls.leaveUnset(Entry, Slot.Family);
      if (Left.size() == Slot.Readers.size() && !Unset)
        continue;
      if (!Changed)
        Changed = &Settled.emplace(Entry, *Effect).first->second;
      if (Left.empty() || Unset)
        Changed->UnreadHomeSpills.push_back(Slot.Spill);
      Changed->SlotReads[I].Readers = std::move(Left);
      Changed->SlotReads[I].Unset = Unset;
    }
  }
  return Settled;
}

} // namespace neverd
