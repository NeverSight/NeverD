//===- FastTemplates.h - Shared instruction lifts ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Instruction lifts shared within a FAST reading or a prepared view.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTTEMPLATES_H
#define NEVERD_LIB_FAST_FASTTEMPLATES_H

#include "FastOperation.h"

#include "neverd/fast/Limits.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>

namespace neverd::fast {

struct RegisterModel;

/// One reading has one architecture and one immutable image. Each decoder
/// chooses the encodings it can reuse and supplies their matching rule.
/// The walk binds occurrence-specific inputs and keeps its own evaluation bits.
class LiftTemplates {
public:
  struct VariableField {
    uint8_t Bytes : 3 = 0;
    uint8_t Operation : 5 = 0;
    uint8_t Relative : 1 = false;
    uint8_t Literal : 6 = 0;
    uint8_t Immediate : 1 = false;
  };
  static_assert(limits::kMaxTemplateOps <= 32);

  /// What the evaluation of an occurrence needs of a shared lift, in one line
  /// of the cache: its operations, and what reading them backwards found.
  /// The lifts lie in the order they were published in, so the ones that
  /// recur most, which are met first, lie together.
  struct alignas(64) Lift {
    const WalkOp *Data = nullptr;
    uint8_t Count = 0;
    // Which operations nothing reads where the flags Out, of those the lift
    // writes, are read after it (BlockEvaluator::markUnseen()): the flags In
    // are read before it then, and Own are the cells it writes.
    enum State : uint8_t { Empty, Filling, Ready };
    std::atomic<State> Marked{Empty};
    uint8_t Seen;
    uint8_t Dead[limits::kMaxTemplateOps];
    uint64_t Out;
    uint64_t In;
    uint64_t Own;

    llvm::ArrayRef<WalkOp> ops() const { return {Data, Count}; }
  };
  static_assert(sizeof(Lift) == 64);

  struct Entry {
    uint64_t Bytes = 0;
    // An exact encoding longer than Bytes needs no mask. Its last four
    // bytes complete the comparison, overlapping the first word if needed.
    union {
      uint64_t Mask = 0;
      uint32_t Tail;
    };
    enum State : uint8_t { Empty, Filling, Ready };
    std::atomic<State> Status = Empty;
    uint8_t Size = 0;
    VariableField Field;
    std::atomic<uint8_t> Candidate{0};
    bool Floating : 1 = false;
    bool CallsIndirectly : 1 = false;
    bool Intrinsic : 1 = false;
    bool WritesVector : 1 = false;
    uint8_t Count = 0;
    // The set of register cells its operations write (Storage::WriteSets).
    uint8_t Writes = 0;
    // One-based, among Storage::Lifts.
    uint16_t Number = 0;

    // Pack the bytes on either side of the displacement into the same
    // word. Both the opcode and the complete literal participate in the
    // comparison, including literal bytes beyond the first eight bytes.
    static uint64_t withLiteral(uint64_t Word, const uint8_t *Code,
                                unsigned Prefix, unsigned Offset,
                                uint8_t Literal) {
      const uint64_t Bits =
          Literal == 1 ? Code[Offset]
                       : llvm::support::endian::read32le(Code + Offset);
      return (Word & (UINT64_MAX >> (64 - Prefix * 8))) |
             (Bits << (Prefix * 8));
    }

    bool matches(uint64_t Word, const uint8_t *Code, size_t Available,
                 int64_t &Delta) const {
      if (!Size || Size > Available)
        return false;
      if (!Field.Bytes) {
        if (Size <= sizeof(Word))
          return (Word & Mask) == Bytes;
        return Word == Bytes && llvm::support::endian::read32le(
                                    Code + Size - sizeof(Tail)) == Tail;
      }
      if (Field.Literal)
        Word = withLiteral(Word, Code, Size - Field.Literal - Field.Bytes,
                           Size - Field.Literal, Field.Literal);
      if ((Word & Mask) != Bytes)
        return false;
      const uint8_t *At = Code + Size - Field.Literal - Field.Bytes;
      Delta = Field.Bytes == 1
                  ? static_cast<int8_t>(*At)
                  : static_cast<int32_t>(llvm::support::endian::read32le(At));
      // A zero displacement can remove the address addition altogether.
      // A zero immediate has the same COPY as any other dword.
      return Delta != 0 || Field.Immediate;
    }

    void rebind(llvm::MutableArrayRef<WalkOp> Copy, va_t Next,
                int64_t Delta) const {
      WalkOp &Op = Copy[Field.Operation];
      if (Field.Immediate)
        Op.Inputs[0].Offset = static_cast<uint32_t>(Delta);
      else
        Op.Inputs[1].Offset = static_cast<uint64_t>(Delta);
      Op.Bind = WalkOp::Binding::None;
      if (Field.Relative) {
        Copy.front().Inputs[0].Offset = Next;
        Copy.front().Bind = WalkOp::Binding::None;
      }
    }
  };

  /// A transfer with an invariant lift except for its target and any
  /// link register write. Each architecture checks the encoding and
  /// operands before publishing a slot. Every walk resolves its own edges.
  struct Control {
    Entry *Slot = nullptr;
    va_t Target = InvalidVA;
    uint16_t Size = 0;
    uint8_t TargetBytes = 8;

    bool ready() const {
      return Slot &&
             Slot->Status.load(std::memory_order_acquire) == Entry::Ready;
    }

    void publish(const LiftTemplates &Owner, llvm::ArrayRef<WalkOp> Lifted,
                 uint64_t Writes, bool WritesLink = false) const {
      Entry::State Expected = Entry::Empty;
      if (!Slot->Status.compare_exchange_strong(Expected, Entry::Filling,
                                                std::memory_order_relaxed))
        return;
      auto Copy = Owner.copy(*Slot, Lifted);
      if (WritesLink)
        Copy.front().Bind = WalkOp::Binding::NextPC;
      if (Copy.back().Opcode != NdOp::RETURN)
        Copy.back().Bind = WalkOp::Binding::Target;
      Slot->Writes = Owner.Cache->placeOf(Writes);
      Slot->Status.store(Entry::Ready, std::memory_order_release);
    }
  };

  static constexpr size_t ScalarLiftSlots =
      (size_t{1} << limits::kWideTemplateIndexBits) *
      limits::kScalarTemplateWays;
  static_assert(limits::kX86TemplateIndexBits <=
                limits::kWideTemplateIndexBits);
  struct Storage {
    Storage(Arch Kind, bool BindImmediates, uint64_t CodeBytes, size_t Extra,
            const RegisterModel *ViewModel = nullptr)
        : Kind(Kind),
          IndexBits(Kind == Arch::X86 ? limits::kX86TemplateIndexBits
                    : Kind == Arch::AArch64
                        ? limits::kWideTemplateIndexBits
                        : indexBits(CodeBytes, ViewModel != nullptr)),
          ExtraSlots(Extra), Entries(std::make_unique<Entry[]>(slotCount())),
          Controls(Entries.get() + scalarCount()),
          Lifts(static_cast<Lift *>(::operator new[](
              slotCount() * sizeof(Lift), std::align_val_t(alignof(Lift))))),
          KeptAtOnce(Kind == Arch::AArch64 ? 0
                     : CodeBytes / limits::kX64TemplateCodeBytes <=
                             scalarCount()
                         ? slotCount()
                         : slotCount() / limits::kX64TemplateOpenShare),
          MarkedFor(ViewModel), ForPages(ViewModel != nullptr),
          Wide(Kind == Arch::X64), BindImmediates(BindImmediates) {}

    size_t scalarCount() const {
      return (size_t{1} << IndexBits) * limits::kScalarTemplateWays;
    }
    size_t slotCount() const { return scalarCount() + ExtraSlots; }

    /// The operations of \p Slot, which is published.
    llvm::ArrayRef<WalkOp> ops(const Entry &Slot) const {
      return Lifts[Slot.Number - 1].ops();
    }
    // Every slot is filled once at most, and has room for its lift.
    Lift &publish(Entry &Slot) {
      const uint32_t Number = NumLifts.fetch_add(1, std::memory_order_relaxed);
      assert(Number < slotCount());
      Slot.Number = static_cast<uint16_t>(Number + 1);
      return *new (&Lifts[Number]) Lift;
    }
    /// Whether the marks of the lifts are those of \p Registers, as they are
    /// of the first model asked for: its cells are what they name.
    bool marksFor(const RegisterModel &Registers) {
      if (!MarkedFor)
        MarkedFor = &Registers;
      return MarkedFor == &Registers;
    }

    // A small image has few lifts to keep, and a table of every worker's
    // first reading that is mostly left empty would still be written once.
    static unsigned indexBits(uint64_t CodeBytes, bool ForPages) {
      static_assert(limits::kMinWideTemplateIndexBits <=
                        limits::kX64ViewTemplateIndexBits &&
                    limits::kX64ViewTemplateIndexBits <=
                        limits::kWideTemplateIndexBits);
      const uint64_t Buckets = CodeBytes / (limits::kX64TemplateCodeBytes *
                                            limits::kScalarTemplateWays);
      return std::clamp(static_cast<unsigned>(llvm::Log2_64_Ceil(Buckets | 1)),
                        limits::kMinWideTemplateIndexBits,
                        ForPages ? limits::kX64ViewTemplateIndexBits
                                 : limits::kWideTemplateIndexBits);
    }

    // Lifts write few different sets of registers. An entry names its own by
    // the place it has here; zero names none, for a set that found no place.
    // An entry is published after its set was written, under the lock.
    static constexpr uint8_t WritesNothing = 1;
    uint8_t placeOf(uint64_t Cells) {
      if (!Cells)
        return WritesNothing;
      constexpr unsigned First = WritesNothing + 1, Tries = 8;
      const unsigned Places = static_cast<unsigned>(WriteSets.size()) - First;
      std::lock_guard Hold(Lock);
      unsigned At = (Cells * 0x9e3779b97f4a7c15ULL >> 32) % Places;
      for (unsigned Try = 0; Try < Tries; ++Try, At = (At + 1) % Places) {
        uint64_t &Set = WriteSets[First + At];
        if (!Set)
          Set = Cells;
        if (Set == Cells)
          return static_cast<uint8_t>(First + At);
      }
      return 0;
    }

    // Keep one arena per whole-image worker, or one for all readers of
    // a prepared view. The last reference releases the table and arenas.
    std::mutex Lock;
    std::deque<llvm::BumpPtrAllocator> Arenas;
    const Arch Kind;
    const unsigned IndexBits;
    const size_t ExtraSlots;
    std::unique_ptr<Entry[]> Entries;
    Entry *const Controls;
    // Room for as many as there are slots, which takes no memory until they
    // are published.
    struct FreeLifts {
      void operator()(Lift *All) const {
        static_assert(std::is_trivially_destructible_v<Lift>);
        ::operator delete[](All, std::align_val_t(alignof(Lift)));
      }
    };
    std::unique_ptr<Lift[], FreeLifts> Lifts;
    std::atomic<uint32_t> NumLifts{0};
    // The x86 table admits cold lifts while it has room. An arm64 kernel
    // has many one-off encodings. Its scalar entries must recur first.
    const size_t KeptAtOnce;
    // A view publishes the table with its immutable register model already
    // attached. Separate page readers do not share a walk storage lock.
    const RegisterModel *MarkedFor;
    const bool ForPages;
    const bool Wide;
    const bool BindImmediates;
    std::array<uint64_t, 256> WriteSets{};
  };
  using Table = std::shared_ptr<Storage>;

  /// Only workers sharing a table can retain operations by reference.
  const Table &published() const { return Published; }
  bool enabled() const { return Cache != nullptr; }

  /// The operations of \p Slot; whether the cells they write are noted, and
  /// which they are.
  llvm::ArrayRef<WalkOp> ops(const Entry &Slot) const {
    return Cache->ops(Slot);
  }
  static bool notesWrites(const Entry &Slot) { return Slot.Writes != 0; }
  uint64_t writes(const Entry &Slot) const {
    return Cache->WriteSets[Slot.Writes];
  }

protected:
  // All workers of a reading bind the same architecture, image and policy.
  void open(Arch Kind, bool BindImmediates, size_t ExtraSlots, Table *Shared,
            uint64_t CodeBytes = 0, const RegisterModel *ViewModel = nullptr) {
    Table &Owner = Shared ? *Shared : Local;
    if (!Owner)
      Owner = std::make_shared<Storage>(Kind, BindImmediates, CodeBytes,
                                        ExtraSlots, ViewModel);
    if (Owner->Kind != Kind || Owner->BindImmediates != BindImmediates)
      return;
    if (Cache != Owner.get())
      LiftArena = nullptr;
    Cache = Owner.get();
    if (Shared)
      Published = Owner;
  }

  template <class Predicate>
  const Entry *probe(uint32_t Hash, Entry *&Vacant, Predicate Matches) const {
    const size_t Start =
        (Hash >> (32 - Cache->IndexBits)) * limits::kScalarTemplateWays;
    llvm::MutableArrayRef<Entry> Choices(Cache->Entries.get() + Start,
                                         limits::kScalarTemplateWays);
    Vacant = nullptr;
    for (Entry &Slot : Choices) {
      // No reader waits for a lift. Only a published entry can be
      // inspected, and it stays immutable until every worker has joined.
      const auto Status = Slot.Status.load(std::memory_order_acquire);
      if (Status == Entry::Empty) {
        Vacant = &Slot;
        break;
      }
      if (Status == Entry::Ready && Matches(Slot))
        return &Slot;
    }
    return nullptr;
  }

  // Admission decides whether to store this occurrence. A reader still
  // checks the entire key before it reuses an entry.
  bool claim(Entry &Slot, uint64_t Bytes, uint32_t Tail = 0) const {
    const uint8_t Hash = ((Bytes ^ Tail) * 0x9e3779b97f4a7c15ULL) >> 56;
    const uint8_t Tag = Hash ? Hash : 1;
    if (Cache->NumLifts.load(std::memory_order_relaxed) >= Cache->KeptAtOnce &&
        Slot.Candidate.load(std::memory_order_relaxed) != Tag) {
      Slot.Candidate.store(Tag, std::memory_order_relaxed);
      return false;
    }
    // The decoder may have raced another worker for this empty slot.
    // The loser already has its own lift and needs nothing from the winner.
    Entry::State Expected = Entry::Empty;
    return Slot.Status.compare_exchange_strong(Expected, Entry::Filling,
                                               std::memory_order_relaxed);
  }

  // Reserve storage once per published lift, including any operands
  // beyond its inline pairs. Readers never touch the allocator.
  llvm::MutableArrayRef<WalkOp> copy(Entry &Slot, llvm::ArrayRef<WalkOp> Ops,
                                     size_t Extra = 0) const {
    static_assert(limits::kMaxTemplateOps <= UINT8_MAX);
    static_assert(std::is_trivially_destructible_v<WalkOp> &&
                  std::is_trivially_destructible_v<WalkVar>);
    // Page workers are short-lived. Keep a single arena for their table
    // instead of retaining one allocator per request that adds a lift.
    // Only the publishing path takes the lock.
    std::unique_lock<std::mutex> PageLock(Cache->Lock, std::defer_lock);
    if (Cache->ForPages) {
      PageLock.lock();
      if (Cache->Arenas.empty())
        Cache->Arenas.emplace_back();
      LiftArena = &Cache->Arenas.front();
    } else if (!LiftArena) {
      std::lock_guard Hold(Cache->Lock);
      LiftArena = &Cache->Arenas.emplace_back();
    }
    WalkOp *Data = LiftArena->Allocate<WalkOp>(Ops.size());
    std::uninitialized_copy_n(Ops.begin(), Ops.size(), Data);
    llvm::MutableArrayRef<WalkOp> Copy(Data, Ops.size());
    if (Extra) {
      WalkVar *Next = LiftArena->Allocate<WalkVar>(Extra);
      for (WalkOp &Op : Copy) {
        if (!Op.Inputs.More)
          continue;
        const size_t Count = Op.NumInputs - WalkOp::Operands::Inline;
        std::uninitialized_copy_n(Op.Inputs.More, Count, Next);
        Op.Inputs.More = Next;
        Next += Count;
      }
    }
    Slot.Count = static_cast<uint8_t>(Ops.size());
    Lift &To = Cache->publish(Slot);
    To.Data = Data;
    To.Count = Slot.Count;
    return Copy;
  }

  Table Local, Published;
  mutable llvm::BumpPtrAllocator *LiftArena = nullptr;
  Storage *Cache = nullptr;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTTEMPLATES_H
