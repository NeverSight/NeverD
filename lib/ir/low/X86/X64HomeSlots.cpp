//===- X64HomeSlots.cpp - Reads of homed register arguments ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/X86/X64HomeSlots.h"

#include "../../X86/VariadicTail.h"
#include "../ArgumentRegisterOrigins.h"
#include "X64AddressWalk.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {

using namespace x64_walk;

namespace {

/// The body whose first block stores its argument registers.
class HomeSpillWalk final : public AddressWalk {
public:
  HomeSpillWalk(const BinaryImage &Img, CallRegisterBodyView F,
                const IntegerArgumentLayout &Layout,
                const libc::StackProbeIndex *StackProbes)
      : AddressWalk(Img, F, Layout,
                    StackKey{false, getTargetRegInfo(Arch::X64).StackPointer},
                    StackProbes),
        First(F.Blocks.data()) {}

  std::array<std::optional<X64HomeSpill>, kHomeSlots> Spills;
  /// Whether the body stores a value of its own in the slot.
  std::array<bool, kHomeSlots> Own{};

private:
  /// Whether the argument register at \p Position still holds what the function
  /// was entered with where \p Store of its first block runs.
  bool holdsIncoming(const LowOp &Store, size_t Position) const {
    for (const LowOp &Op : First->Ops) {
      if (&Op == &Store)
        return true;
      if (changes(Op, Layout.Registers[Position]))
        return false;
    }
    return false;
  }

  void observe(size_t K, WalkState &S) {
    if (S.Held[K] && Spills[K])
      Spills[K]->Read = true;
  }
  void observeAll(WalkState &S) {
    for (size_t K = 0; K < kHomeSlots; ++K)
      observe(K, S);
    Escaped = true;
  }

  /// \p Callee, or code out of sight, has the address \p At of the caller's
  /// argument area from here on.  Such an address leads to the object there
  /// alone, but for a va_list, which steps up from the slot it starts at over
  /// slots the body stores nothing of its own in.
  void handOn(va_t Callee, unsigned Position, int64_t At, const WalkState &S) {
    for (size_t K = 0; K < kHomeSlots; ++K) {
      if (!S.Held[K] || !Spills[K])
        continue;
      const bool Beside = At < homeSlot(K) || At >= homeSlot(K) + kPointerBytes;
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
      Escaped = true;
    } else {
      observeAll(S);
    }
    return true;
  }

  bool pass(va_t Callee, unsigned Position, const StackValue &Address,
            WalkState &S) override {
    const auto At = Address.exact();
    if (!At || *At < kPointerBytes)
      return escape(Address, S);
    handOn(Callee, Position, *At, S);
    return true;
  }

  bool store(const LowBlock &Block, const LowOp &Op, WalkState &S) override {
    const bool Entry = &Block == First;
    const auto At = stackValueOf(S.Sure, Op.Inputs[0]).exact();
    if (!At || Op.NumInputs != 2 ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return true;
    const NdVar &Value = Op.Inputs[1];
    for (size_t K = 0; K < kHomeSlots; ++K) {
      for (unsigned Byte = 0; Byte < kPointerBytes; ++Byte)
        if (*At <= homeSlot(K) + Byte && homeSlot(K) + Byte - *At < Value.Size)
          S.Held[K] &= uint8_t(~(1u << Byte));
      if (!Entry || *At != homeSlot(K) || !Value.isReg() || !Value.Size ||
          Value.Size > kPointerBytes || Value.Offset != Layout.Registers[K] ||
          !holdsIncoming(Op, K)) {
        Own[K] |= *At < homeSlot(K) + kPointerBytes &&
                  homeSlot(K) < *At + int64_t(Value.Size);
        continue;
      }
      // A store of the register ahead of this one counts as a read of it.
      Spills[K] =
          X64HomeSpill{K, size_t(&Op - Block.Ops.data()), Escaped, {}, true};
      S.Held[K] = Whole[K] = uint8_t(0xFFu >> (kPointerBytes - Value.Size));
    }
    return true;
  }

  const LowBlock *First;
  /// The bytes of each slot its spill stores.
  std::array<uint8_t, kHomeSlots> Whole{};
  /// Code this body does not show may read the slots.  The first block, whose
  /// spills this is for, runs once and ahead of every other.
  bool Escaped = false;
};

/// The operations of a body that use the home slots from its first variable
/// argument on, and the words behind them, as no variadic body does.
class OwnValueWalk final : public AddressWalk {
public:
  /// \p Homes are the stores of the variable arguments (x64VariadicHomes).
  OwnValueWalk(const BinaryImage &Img, CallRegisterBodyView F,
               const IntegerArgumentLayout &Layout,
               llvm::ArrayRef<X64HomeStore> Homes,
               const libc::StackProbeIndex *StackProbes)
      : AddressWalk(Img, F, Layout,
                    StackKey{false, getTargetRegInfo(Arch::X64).StackPointer},
                    StackProbes),
        Body(F), Homes(Homes) {
    for (const auto &[Index, Block] : llvm::enumerate(F.Blocks))
      IndexOfId.emplace(Block.Id, Index);
  }

  /// Whether the registers hold what the function was entered with where the
  /// homes are stored, and the body reads it nowhere else.
  bool homesArguments() const {
    return llvm::all_of(Homes, [&](const X64HomeStore &Home) {
      return holdsIncoming(Home) && !readsBeside(Home);
    });
  }

  std::set<const LowOp *> Found;

private:
  /// On the one way there from the entry.
  bool holdsIncoming(const X64HomeStore &Home) const {
    const uint64_t Register = Layout.Registers[Home.Position];
    size_t At = Home.Block, End = Home.Op;
    for (size_t Left = Body.Blocks.size(); Left; --Left) {
      const LowBlock &Block = Body.Blocks[At];
      if (!Block.ExceptionalPreds.empty() ||
          llvm::any_of(llvm::ArrayRef(Block.Ops).take_front(End),
                       [&](const LowOp &Op) { return changes(Op, Register); }))
        return false;
      if (!At)
        return Block.Preds.empty();
      if (Block.Preds.size() != 1)
        return false;
      const auto Pred = IndexOfId.find(Block.Preds.front());
      if (Pred == IndexOfId.end())
        return false;
      At = Pred->second;
      End = Body.Blocks[At].Ops.size();
    }
    return false;
  }

  bool readsBeside(const X64HomeStore &Home) const {
    const uint64_t Register = Layout.Registers[Home.Position];
    const auto Reads = [&](const LowOp &Op) {
      return !isLowSelfXor(Op) && !lowAbsorbingConstant(Op) &&
             llvm::any_of(llvm::ArrayRef(Op.Inputs, Op.NumInputs),
                          [&](const NdVar &In) {
                            return In.isReg() && In.Offset / kPointerBytes ==
                                                     Register / kPointerBytes;
                          });
    };
    std::vector<bool> Seen(Body.Blocks.size());
    std::vector<size_t> Work{0};
    Seen.front() = true;
    while (!Work.empty()) {
      const size_t At = Work.back();
      Work.pop_back();
      const LowBlock &Block = Body.Blocks[At];
      bool Held = true;
      for (size_t I = 0; Held && I < Block.Ops.size(); ++I) {
        if ((At != Home.Block || I != Home.Op) && Reads(Block.Ops[I]))
          return true;
        Held = !changes(Block.Ops[I], Register);
      }
      if (!Held)
        continue;
      for (const int Id : Block.Succs)
        if (const auto Next = IndexOfId.find(Id);
            Next != IndexOfId.end() && !Seen[Next->second]) {
          Seen[Next->second] = true;
          Work.push_back(Next->second);
        }
    }
    return false;
  }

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
  bool store(const LowBlock &, const LowOp &Op, WalkState &S) override {
    const auto At = stackValueOf(S.Sure, Op.Inputs[0]).exact();
    note(Op, At && *At >= homeSlot(Homes.front().Position) &&
                 llvm::none_of(Homes, [&](const X64HomeStore &Home) {
                   return &Op == &Body.Blocks[Home.Block].Ops[Home.Op];
                 }));
    return true;
  }

  CallRegisterBodyView Body;
  llvm::ArrayRef<X64HomeStore> Homes;
  std::map<int, size_t> IndexOfId;
};

} // namespace

std::vector<X64HomeStore>
x64VariadicHomes(const BinaryImage &Img, CallRegisterBodyView F, int64_t List,
                 llvm::ArrayRef<X64HomeStore> Stores,
                 const libc::StackProbeIndex *StackProbes) {
  const auto Layout = homeSlotLayout(Img);
  // C names one parameter at least before the variable ones.
  if (!Layout || List < homeSlot(1) || List >= homeSlot(kHomeSlots) ||
      (List - homeSlot(0)) % kPointerBytes)
    return {};
  const size_t First = size_t((List - homeSlot(0)) / kPointerBytes);
  for (const X64HomeStore &Head : Stores) {
    if (Head.Position != First)
      continue;
    std::vector<X64HomeStore> Homes{Head};
    for (size_t K = First + 1; K < kHomeSlots; ++K)
      if (const auto Next = llvm::find_if(Stores,
                                          [&](const X64HomeStore &Store) {
                                            return Store.Position == K &&
                                                   Store.Block == Head.Block;
                                          });
          Next != Stores.end())
        Homes.push_back(*Next);
    if (Homes.size() != kHomeSlots - First)
      continue;
    OwnValueWalk Walk(Img, F, *Layout, Homes, StackProbes);
    if (!Walk.homesArguments())
      return {};
    size_t Work = 0;
    // What the walk finds holds without the blocks only a handler enters,
    // which it does not reach.
    (void)walk(F, bodyEntry(), Work,
               [&](const LowBlock &Block, size_t I, WalkState &S) {
                 return Walk.step(Block, I, S);
               });
    if (Work <= limits::ir::kCallRegisterUnreadWork && !Walk.Found.empty())
      return {};
    return Homes;
  }
  return {};
}

std::vector<X64HomeSpill>
x64HomeSpills(const BinaryImage &Img, CallRegisterBodyView F,
              const libc::StackProbeIndex *StackProbes) {
  const auto Layout = homeSlotLayout(Img);
  if (!Layout || !walkable(F) || !F.Blocks.front().Preds.empty())
    return {};
  HomeSpillWalk Walk(Img, F, *Layout, StackProbes);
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
  ArgumentReadWalk Walk(Img, F, Layout, std::nullopt, StackProbes);
  Result.Bounded =
      walk(F, argumentEntry(Layout.Registers[Position], /*ThroughHomes=*/false),
           Result.Work, [&](const LowBlock &Block, size_t I, WalkState &S) {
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
  explicit ArgumentRegisterCalls(
      const LocalRegisterEffectRefs &Effects,
      llvm::ArrayRef<std::pair<va_t, va_t>> Tails = {})
      : Effects(Effects) {
    for (const uint64_t Register :
         getTargetRegInfo(Arch::X64)
             .integerArgumentLayout(BinaryFormat::COFF)
             .Registers)
      Families.push_back(*gprFamilyOf(Arch::X64, Register));
    if (!Tails.empty())
      collectCallers(Tails);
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
      for (const va_t Caller : incoming(Callee).Callers)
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

  bool preparesSuffix(va_t Entry, size_t First) {
    const auto &Known = incoming(Entry);
    return !Known.Callers.empty() &&
           llvm::all_of(
               llvm::ArrayRef(Families).drop_front(First),
               [&](unsigned Family) { return (Known.Prepared >> Family) & 1; });
  }

  struct HomeCalls {
    llvm::SmallPtrSet<const RegisterStep *, 2> Sites;
    llvm::ArrayRef<unsigned> Families;
  };

  /// A local variadic prologue homes its unnamed words. A wrapper reading
  /// an incoming stack argument takes all earlier positions. When it leaves
  /// the entire unnamed register suffix in place and its own callers prepare
  /// those words, the prologue reads them on the wrapper's behalf.
  std::optional<HomeCalls> handedToHomes(va_t Entry,
                                         const LocalRegisterEffect &Effect) {
    if (Effect.Incomplete || Effect.UnknownEntryReads ||
        Effect.UnknownStackReads || Effect.ExactStackArgs <= 0 ||
        Effect.VariadicFrom >= 0 ||
        (Effect.Blocks.size() != 1 && !canTraceRegisterSetups(Effect)) ||
        Effect.Callees.size() != 1)
      return std::nullopt;
    const auto Target = Effects.find(*Effect.Callees.begin());
    if (Target == Effects.end() || Target->second->Incomplete ||
        Target->second->VariadicFrom <= 0)
      return std::nullopt;
    const size_t First = Target->second->VariadicFrom;
    if (First >= Families.size())
      return std::nullopt;
    const auto Suffix = llvm::ArrayRef(Families).drop_front(First);
    if (!preparesSuffix(Entry, First))
      return std::nullopt;
    HomeCalls Found;
    Found.Families = Suffix;
    visitArgumentOrigins(
        Effect.Blocks, Families,
        [](const RegisterStep &) { return ~GPRFamilyMask{0}; },
        [&](const RegisterStep &Step, const ArgumentOrigins &Origins) {
          if (Step.Callee == Target->first && !Step.FixedArguments &&
              !Step.TailCallee &&
              llvm::all_of(llvm::ArrayRef(Origins).drop_front(First),
                           [](uint8_t O) { return O == EntryValue; }))
            Found.Sites.insert(&Step);
        });
    if (Found.Sites.empty())
      return std::nullopt;
    return Found;
  }

private:
  struct Incoming {
    std::vector<va_t> Callers;
    GPRFamilyMask Prepared = ~GPRFamilyMask{0};
  };

  /// A proven tail can pass on the unnamed words it received. Defer
  /// these edges until every other call site has contributed its own
  /// setup. The register suffix is the same along the entire path.
  void collectCallers(llvm::ArrayRef<std::pair<va_t, va_t>> Tails) {
    const std::map<va_t, va_t> Forward(Tails.begin(), Tails.end());
    for (const auto &[Caller, Effect] : Effects)
      visitWholeRegisterSetups(
          *Effect, [&](const RegisterStep &Step, GPRFamilyMask Set) {
            auto &Known = Callers[Step.Callee];
            const auto Jump =
                Step.TailCallee ? Forward.find(Caller) : Forward.end();
            if (Effect->Incomplete || Step.FixedArguments)
              Known.Prepared = 0;
            else if (Jump == Forward.end() || Jump->second != Step.Callee)
              Known.Prepared &= Set;
            if (!Effect->Incomplete &&
                (Known.Callers.empty() || Known.Callers.back() != Caller))
              Known.Callers.push_back(Caller);
          });
    // Tails are ordered from the prologue out. Meet the evidence in
    // reverse so every outer caller contributes before its callee.
    for (const auto &[Entry, Target] : llvm::reverse(Tails)) {
      const auto &Outer = Callers[Entry];
      Callers[Target].Prepared &= Outer.Callers.empty() ? 0 : Outer.Prepared;
    }
  }

  const Incoming &incoming(va_t Entry) {
    if (Callers.empty())
      collectCallers({});
    return Callers[Entry];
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
  std::map<va_t, Incoming> Callers;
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
    if (auto Homes = Calls.handedToHomes(Entry, *Effect)) {
      Changed = &Settled.emplace(Entry, *Effect).first->second;
      for (auto [B, Block] : llvm::enumerate(Effect->Blocks))
        for (auto [I, Step] : llvm::enumerate(Block.Steps))
          if (Homes->Sites.contains(&Step))
            for (unsigned Family : Homes->Families)
              Changed->Blocks[B].Steps[I].Reads[Family] =
                  getTargetRegInfo(Arch::X64).FullRegWidth;
    }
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

std::optional<X64VariadicTail> x64VariadicTail(CallRegisterBodyView Body,
                                               va_t Entry, size_t First) {
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Registers =
      TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  if (!First || First >= Registers.size() || !lowBlocksShowEveryEntry(Body))
    return std::nullopt;
  const auto *Last = detail::variadicTailBlock<LowBlock>(
      Body.Blocks, Entry, [](const auto &V) { return V.Offset; });
  if (!Last)
    return std::nullopt;
  X64VariadicTail Jump;
  for (const LowBlock &Block : Body.Blocks) {
    llvm::ArrayRef<LowOp> Ops = Block.Ops;
    if (&Block == Last) {
      if (Ops.back().Opcode == NdOp::RETURN)
        Ops = Ops.drop_back();
      if (Ops.empty())
        return std::nullopt;
      const LowOp &Tail = Ops.back();
      if ((Tail.Opcode != NdOp::CALL && Tail.Opcode != NdOp::BRANCH) ||
          !Tail.NumInputs || !Tail.Inputs[0].isConst())
        return std::nullopt;
      Jump.Target = Tail.Inputs[0].Offset;
    }
    // Each block ends with the transfer checked here or by variadicTailBlock.
    for (const LowOp &Op : Ops.drop_back()) {
      if (!detail::isVariadicTailSetup(Op.Opcode) ||
          (!Op.Output.isReg() && !Op.Output.isTemp()) ||
          (Op.Output.isReg() && Op.Output.Offset == TRI.StackPointer))
        return std::nullopt;
      if (!Op.Output.isReg())
        continue;
      for (uint64_t Register : Registers.drop_front(First)) {
        const auto &Out = Op.Output;
        if (Out.Offset >= Register + TRI.FullRegWidth ||
            (Out.Offset < Register && Register - Out.Offset >= Out.Size))
          continue;
        const auto Bit = GPRFamilyMask{1} << *gprFamilyOf(Arch::X64, Register);
        if (Out.Offset != Register || (Out.Size != 1 && Out.Size != 2) ||
            Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
            !Op.Inputs[0].isConst() || Op.Inputs[0].Size != Out.Size ||
            (Jump.Partial & Bit))
          return std::nullopt;
        Jump.Partial |= Bit;
      }
    }
  }
  return Jump;
}

// The target reads unnamed words through its va_list. Require the original
// registers to reach the jump, possibly with their low bytes replaced.
static std::optional<GPRFamilyMask>
forwardedParts(const LocalRegisterEffect &Effect, va_t Target,
               llvm::ArrayRef<uint64_t> Registers) {
  if (Effect.BodyUnknown)
    return std::nullopt;
  GPRFamilyMask Suffix = 0, Partial = 0;
  for (uint64_t Register : Registers)
    Suffix |= GPRFamilyMask{1} << *gprFamilyOf(Arch::X64, Register);
  bool Tail = false;
  for (const RegisterBlock &Block : Effect.Blocks)
    for (const RegisterStep &S : Block.Steps) {
      Tail |= S.TailCallee && S.Callee == Target;
      for (uint64_t Register : Registers) {
        const unsigned K = *gprFamilyOf(Arch::X64, Register);
        if (S.Reads[K] || ((S.Kills >> K) & 1))
          return std::nullopt;
        if (S.LowWrites[K])
          Partial |= GPRFamilyMask{1} << K;
      }
    }
  // A write of DH changes RDX without killing it or writing its low byte.
  if (!Tail || (Effect.BodyWrites & Suffix) != Partial)
    return std::nullopt;
  return Partial;
}

std::vector<std::pair<va_t, va_t>>
x64VariadicTails(const LocalRegisterEffectRefs &Effects,
                 const X64ArgumentReads::BodyVisitor &Visit) {
  detail::VariadicTailPaths Paths;
  for (const auto &[Entry, E] : Effects) {
    if (E->Incomplete)
      continue;
    if (E->VariadicFrom >= 0)
      Paths.addPrologue(Entry, E->VariadicFrom);
    else if (E->StackTailCallees.size() == 1 && !E->UnknownEntryReads &&
             !E->CallsFixedContract)
      Paths.addJump(Entry, *E->StackTailCallees.begin());
  }
  std::vector<std::pair<va_t, va_t>> Tails;
  std::map<va_t, size_t> PartialFrom;
  const auto &TRI = getTargetRegInfo(Arch::X64);
  const auto Registers =
      TRI.integerArgumentLayout(BinaryFormat::COFF).Registers;
  Paths.visit([&](va_t Entry, va_t Target, size_t First) {
    const auto &E = *Effects.at(Entry);
    if (First >= Registers.size())
      return false;
    const auto Partial = forwardedParts(E, Target, Registers.drop_front(First));
    if (!Partial)
      return false;
    // StackTailCallees proves entry SP reaches the destination. Also
    // require the incoming stack words themselves to be untouched.
    bool Passes = false;
    Visit(Entry, [&](CallRegisterBodyView Body) {
      if (Body.Blocks.size() == E.Blocks.size())
        if (const auto Jump = x64VariadicTail(Body, Entry, First))
          Passes = Jump->Target == Target && Jump->Partial == *Partial;
    });
    if (Passes) {
      Tails.emplace_back(Entry, Target);
      if (*Partial)
        PartialFrom.emplace(Entry, First);
    }
    return Passes;
  });
  if (!PartialFrom.empty()) {
    ArgumentRegisterCalls Calls(Effects, Tails);
    std::set<va_t> Rejected;
    for (const auto &[Entry, Target] : Tails) {
      const auto It = PartialFrom.find(Entry);
      if (Rejected.count(Target) ||
          (It != PartialFrom.end() && !Calls.preparesSuffix(Entry, It->second)))
        Rejected.insert(Entry);
    }
    llvm::erase_if(
        Tails, [&](const auto &Edge) { return Rejected.count(Edge.first); });
  }
  return Tails;
}

} // namespace neverd
