//===- FastX64Templates.h - Short x86 instruction reuse ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared x86 and x64 instruction lifts.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H
#define NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H

#include "../FastOperation.h"

#include "neverd/decode/Decoder.h"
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
#include <optional>
#include <type_traits>

namespace neverd::fast {

struct RegisterModel;

namespace x86detail {

// Unprefixed opcode after an optional REX. MOV, LEA, MOVSXD, CMP and
// TEST have one address. For the other arithmetic families only the
// forms with the direction bit set write a register.
constexpr bool hasSingleAddress(uint8_t Opcode) {
  return (Opcode & 0xfc) == 0x88 || Opcode == 0x8d || Opcode == 0x63 ||
         (Opcode & 0xfc) == 0x38 || (Opcode & 0xfe) == 0x84 ||
         (Opcode < 0x40 && (Opcode & 6) == 2);
}

// Unprefixed MOV or CMP of a literal to a memory operand. Only these
// forms can skip a displacement and still have a literal to compare.
constexpr uint8_t trailingLiteral(uint8_t Opcode, uint8_t ModRM) {
  if ((ModRM & 0xc0) == 0xc0)
    return 0;
  if ((ModRM & 0x38) == 0 && (Opcode & 0xfe) == 0xc6)
    return Opcode == 0xc6 ? 1 : 4;
  if ((ModRM & 0x38) == 0x38 &&
      (Opcode == 0x80 || Opcode == 0x81 || Opcode == 0x83))
    return Opcode == 0x81 ? 4 : 1;
  return 0;
}

// Whether a 64-bit image has only VEX and EVEX instructions start so.
constexpr bool isVectorPrefix(uint8_t First) {
  return First == 0xc4 || First == 0xc5 || First == 0x62;
}

// The bytes of the VEX or EVEX instruction at \p Code. Zero where it goes on
// past \p Available, takes an address relative to its own, or is of a map of
// opcodes whose immediates are not known here.
inline unsigned vectorSize(const uint8_t *Code, size_t Available) {
  const uint8_t First = Code[0];
  unsigned Size = First == 0xc5 ? 2 : First == 0xc4 ? 3 : 4;
  if (Size + 2 > Available)
    return 0;
  const unsigned Map = First == 0xc5   ? 1
                       : First == 0xc4 ? Code[1] & 0x1f
                                       : Code[1] & 7;
  const uint8_t Opcode = Code[Size++];
  const uint8_t ModRM = Code[Size++];
  const unsigned Mode = ModRM >> 6, Base = ModRM & 7;
  // VZEROUPPER and VZEROALL have no ModR/M, and no lift worth keeping.
  if (Map < 1 || Map > 3 || (Map == 1 && Opcode == 0x77) ||
      (Mode == 0 && Base == 5))
    return 0;
  if (Mode != 3 && Base == 4) {
    if (Size == Available)
      return 0;
    if (Mode == 0 && (Code[Size] & 7) == 5)
      Size += 4;
    ++Size;
  }
  Size += Mode == 1 ? 1 : Mode == 2 ? 4 : 0;
  Size += Map == 3 || (Map == 1 && ((Opcode & 0xfc) == 0x70 || Opcode == 0xc2 ||
                                    (Opcode >= 0xc4 && Opcode <= 0xc6)));
  return Size <= Available ? Size : 0;
}

// B8+r without REX.W writes a dword. Neither an operand-size prefix
// nor an eight-byte immediate can use this key.
constexpr bool dwordMove(uint64_t Word, uint8_t Opcode, bool Rex) {
  return (Opcode & 0xf8) == 0xb8 && (!Rex || !(Word & 8));
}

} // namespace x86detail

/// One reading uses one decoder configuration and one immutable image.
/// Its workers share immutable lifts. Each walk binds its own targets.
/// Each site still decides whether its indirect call returns. A plain
/// entry matches all bytes and excludes instruction-pointer operands.
/// A single memory access can match through the ModRM and SIB and
/// rebind its displacement and next PC. A register move can bind its
/// immediate. A vector instruction, whose operations on the elements the walk
/// has made one, matches whole. None of these forms use the x87 stack.
class X64Templates {
public:
  struct VariableField {
    uint8_t Bytes : 3 = 0;
    uint8_t Operation : 5 = 0;
    uint8_t Relative : 1 = false;
    uint8_t Literal : 6 = 0;
    uint8_t Immediate : 1 = false;
  };
  static_assert(limits::kMaxX64TemplateOps <= 32);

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
    uint8_t Dead[limits::kMaxX64TemplateOps];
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

  // The direct transfer encodings never compete for scalar buckets.
  // Each conditional family has one encoding per condition code.
  enum X64ControlSlot : unsigned {
    Return,
    Call,
    Jump8,
    Jump32,
    Conditional8,
    Conditional32 = Conditional8 + 16,
    X64ControlSlots = Conditional32 + 16
  };
  static constexpr size_t ScalarLiftSlots =
      (size_t{1} << limits::kX64TemplateIndexBits) * limits::kX64TemplateWays;
  static constexpr size_t Slots = ScalarLiftSlots + X64ControlSlots;
  static_assert(limits::kX86TemplateIndexBits <= limits::kX64TemplateIndexBits);
  struct Storage {
    Storage(bool Wide, bool BindImmediates, uint64_t CodeBytes,
            const RegisterModel *ViewModel = nullptr)
        : IndexBits(Wide ? indexBits(CodeBytes, ViewModel != nullptr)
                         : limits::kX86TemplateIndexBits),
          Entries(std::make_unique<Entry[]>(scalarCount() + X64ControlSlots)),
          Controls(Entries.get() + scalarCount()),
          Lifts(static_cast<Lift *>(::operator new[](
              slotCount() * sizeof(Lift), std::align_val_t(alignof(Lift))))),
          KeptAtOnce(CodeBytes / limits::kX64TemplateCodeBytes <= scalarCount()
                         ? slotCount()
                         : slotCount() / limits::kX64TemplateOpenShare),
          MarkedFor(ViewModel), ForPages(ViewModel != nullptr), Wide(Wide),
          BindImmediates(BindImmediates) {}

    size_t scalarCount() const {
      return (size_t{1} << IndexBits) * limits::kX64TemplateWays;
    }
    size_t slotCount() const { return scalarCount() + X64ControlSlots; }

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
      static_assert(limits::kMinX64TemplateIndexBits <=
                        limits::kX64ViewTemplateIndexBits &&
                    limits::kX64ViewTemplateIndexBits <=
                        limits::kX64TemplateIndexBits);
      const uint64_t Buckets = CodeBytes / (limits::kX64TemplateCodeBytes *
                                            limits::kX64TemplateWays);
      return std::clamp(static_cast<unsigned>(llvm::Log2_64_Ceil(Buckets | 1)),
                        limits::kMinX64TemplateIndexBits,
                        ForPages ? limits::kX64ViewTemplateIndexBits
                                 : limits::kX64TemplateIndexBits);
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
    const unsigned IndexBits;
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
    // How many are kept the first time they are seen: all of them where every
    // instruction of the code can have a slot. A larger image fills its table,
    // and what comes after the first of its lifts has to recur.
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

  // The owner initializes shared storage under the walk storage lock.
  // A standalone explorer allocates its own table on its first walk.
  void enable(const BinaryImage &Image, const size_t *Budget,
              Table *Shared = nullptr,
              std::optional<uint64_t> LocalBytes = std::nullopt,
              const RegisterModel *ViewModel = nullptr) {
    // A budgeted walk may borrow the prepared viewer's table. It must
    // never allocate its own or borrow one from a whole-program reading.
    if (Budget && (!Shared || !*Shared || !(*Shared)->ForPages))
      return;
    if ((Image.Arch != Arch::X64 && Image.Arch != Arch::X86) ||
        Image.IsRelocatable || !Image.I386GOTPCFields.empty() ||
        !Image.AmbiguousI386GOTPCFields.empty() ||
        !Image.AmbiguousI386GOTOFFFields.empty())
      return;
    const bool Wide = Image.Arch == Arch::X64;
    // A fixed image may classify an immediate as an address without a
    // relocation. Keep its exact bytes in the template.
    const bool BindImmediates =
        Wide && Image.Format == BinaryFormat::COFF && !Image.LoadsAtLinkAddress;
    Table &Owner = Shared ? *Shared : Local;
    if (!Owner) {
      uint64_t Bytes = codeBytes(Image);
      if (Wide && LocalBytes)
        Bytes = std::min(Bytes, *LocalBytes);
      Owner = std::make_shared<Storage>(Wide, BindImmediates, Bytes, ViewModel);
    }
    if (Owner->Wide != Wide || Owner->BindImmediates != BindImmediates)
      return;
    if (Cache != Owner.get())
      LiftArena = nullptr;
    Cache = Owner.get();
    if (Shared)
      Published = Owner;
  }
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

  /// Each plain transfer opcode has one lift. Its only variable operand
  /// is the destination of the final operation. Keep all control decisions
  /// (function ownership, nonreturning calls) local to the new occurrence.
  struct Control {
    Entry *Slot = nullptr;
    va_t Target = InvalidVA;
    uint16_t Size = 0;
    uint8_t TargetBytes = 8;

    bool ready() const {
      return Slot &&
             Slot->Status.load(std::memory_order_acquire) == Entry::Ready;
    }

    void remember(const X64Templates &Owner, const DecodedInsn &DI,
                  llvm::ArrayRef<WalkOp> Lifted, uint64_t Writes) const {
      if (DI.Size != Size || Lifted.empty() ||
          Lifted.size() > limits::kMaxX64TemplateOps)
        return;
      const WalkOp &Last = Lifted.back();
      if (Size == 1) {
        if (Last.Opcode != NdOp::RETURN)
          return;
      } else if ((Last.Opcode != NdOp::CALL && Last.Opcode != NdOp::BRANCH &&
                  Last.Opcode != NdOp::COND_BR) ||
                 !Last.NumInputs ||
                 Last.Inputs[0] != NdVar::cst(Target, TargetBytes)) {
        return;
      }
      for (const WalkOp &Op : Lifted)
        if (Op.Inputs.More || (&Op != &Last && !Op.Output.isTemp()))
          return;
      Entry::State Expected = Entry::Empty;
      if (!Slot->Status.compare_exchange_strong(Expected, Entry::Filling,
                                                std::memory_order_relaxed))
        return;
      auto Copy = Owner.copy(*Slot, Lifted);
      if (Size != 1)
        Copy.back().Bind = WalkOp::Binding::Target;
      Slot->Writes = Owner.Cache->placeOf(Writes);
      Slot->Status.store(Entry::Ready, std::memory_order_release);
    }
  };

  /// No prefixes, indirect operands or return adjustments. In particular,
  /// a call with displacement zero materializes the PC instead of calling.
  LLVM_ATTRIBUTE_ALWAYS_INLINE Control control(const uint8_t *Bytes,
                                               size_t Available, va_t At) {
    assert(enabled());
    Entry *Base = Cache->Controls;
    // The lifter writes a pointer-width call destination but uses eight
    // bytes for branch targets in both modes. Leave wrapping 32-bit
    // transfers to the decoder.
    const auto Direct = [&](unsigned Slot, va_t Target, uint16_t Size) {
      if (!Cache->Wide && (At > UINT32_MAX || Target > UINT32_MAX))
        return Control{};
      const uint8_t Width = Slot == Call && !Cache->Wide ? 4 : 8;
      return Control{Base + Slot, Target, Size, Width};
    };
    const uint8_t Op = Bytes[0];
    if (Op == 0xc3)
      return {Base + Return, InvalidVA, 1};
    if ((Op & 0xf0) == 0x70 || Op == 0xeb) {
      if (Available < 2)
        return {};
      return Direct(Op == 0xeb ? Jump8 : Conditional8 + (Op & 15),
                    At + 2 + static_cast<int8_t>(Bytes[1]), 2);
    }
    if (Op == 0xe8 || Op == 0xe9) {
      if (Available < 5)
        return {};
      const int32_t Delta = llvm::support::endian::read32le(Bytes + 1);
      if (Op == 0xe8 && !Delta)
        return {};
      return Direct(Op == 0xe8 ? Call : Jump32, At + 5 + Delta, 5);
    }
    if (Op == 0x0f && Available >= 6 && (Bytes[1] & 0xf0) == 0x80) {
      const int32_t Delta = llvm::support::endian::read32le(Bytes + 2);
      return Direct(Conditional32 + (Bytes[1] & 15), At + 6 + Delta, 6);
    }
    return {};
  }

  /// The index is only a hint. Match every byte except a displacement
  /// that the original lift proved replaceable. Pad the key at the end
  /// of a range, but never match or publish more bytes than are available.
  static constexpr unsigned ShortBytes = 5;
  static uint64_t word(const uint8_t *Code, size_t Available) {
    if (Available >= sizeof(uint64_t))
      return llvm::support::endian::read64le(Code);
    if (Available < sizeof(uint32_t)) {
      uint64_t Word = 0;
      for (size_t I = 0; I < Available; ++I)
        Word |= uint64_t(Code[I]) << (8 * I);
      return Word;
    }
    if (Available == sizeof(uint32_t))
      return llvm::support::endian::read32le(Code);
    // Two overlapping loads cover a five to seven byte tail.
    const size_t At = Available - sizeof(uint32_t);
    return llvm::support::endian::read32le(Code) |
           (uint64_t(llvm::support::endian::read32le(Code + At)) << (At * 8));
  }
  LLVM_ATTRIBUTE_ALWAYS_INLINE const Entry *
  lookup(uint64_t Word, const uint8_t *Code, size_t Available, int64_t &Delta,
         Entry *&Vacant) const {
    // Distinguish immediates, but keep rebindable displacements out of
    // the key. Avoid hashing the instruction after a push or pop.
    const bool Rex = Cache->Wide && (Word & 0xf0) == 0x40;
    const uint32_t Body = static_cast<uint32_t>(Word >> (Rex ? 8 : 0));
    const uint8_t Opcode = Body;
    const uint8_t ModRM = Body >> 8;
    // The opcode decides which bytes can distinguish two lifts. Only
    // address forms and the remaining ModR/M families depend on byte two.
    enum : uint8_t { Address = 0, Other = 2, Vector = 9 };
    static constexpr auto Widths = [] {
      std::array<uint8_t, 256> Table{};
      for (unsigned Op = 0; Op < Table.size(); ++Op) {
        if ((Op & 0xf0) == 0x50 || Op == 0x90 || Op == 0xa4 || Op == 0x98 ||
            Op == 0x99 || Op == 0xc9)
          Table[Op] = 1;
        else if ((Op & 0xf8) == 0xb8 || Op == 0x81 || Op == 0xc7 ||
                 Op == 0x68 || Op == 0xa9 || (Op < 0x40 && (Op & 7) == 5))
          Table[Op] = 5;
        // Distinguish the opcode and register of common prefixed moves.
        else if (Op == 0xf2 || Op == 0xf3 || Op == 0x66)
          Table[Op] = 4;
        else if (x86detail::isVectorPrefix(Op))
          Table[Op] = Vector;
        else if (x86detail::hasSingleAddress(Op) || Op == 0xff)
          Table[Op] = Address;
        else if (Op == 0x83 || Op == 0x0f || Op == 0xc1 || Op == 0x69 ||
                 Op == 0x6b || Op == 0x80)
          Table[Op] = 3;
        else
          Table[Op] = Other;
      }
      return Table;
    }();
    unsigned Bytes = Widths[Opcode];
    uint64_t IndexWord = Word;
    // Most lookups only need the opcode, ModR/M and any SIB. The less
    // common literal forms must also distinguish the trailing value.
    if (Bytes == Vector) {
      // Prefix, registers, displacement and immediate all tell two apart.
      Bytes = Other;
      if (Cache->Wide) {
        const unsigned Size = x86detail::vectorSize(Code, Available);
        if (!Size || Size > sizeof(Word) + sizeof(uint32_t)) {
          Vacant = nullptr;
          return nullptr;
        }
        Bytes = std::min<unsigned>(Size, sizeof(Word));
        if (Size > sizeof(Word))
          IndexWord ^= llvm::support::endian::read32le(Code + Size - 4) *
                       0x9e3779b97f4a7c15ULL;
      }
    } else if (Bytes == Address) {
      Bytes = 2 + ((ModRM & 0xc0) != 0xc0 && (ModRM & 7) == 4);
    } else if (const uint8_t Literal =
                   x86detail::trailingLiteral(Opcode, ModRM);
               Literal && Cache->Wide && ((ModRM & 0xc0) || (ModRM & 7) == 5)) {
      const unsigned Prefix = 2 + Rex + ((ModRM & 7) == 4);
      const unsigned Offset = Prefix + ((ModRM & 0xc0) == 0x40 ? 1 : 4);
      if (Offset + Literal <= Available) {
        IndexWord = Entry::withLiteral(Word, Code, Prefix, Offset, Literal);
        Bytes = Prefix + Literal - Rex;
      }
    } else if (Bytes == 5 && Cache->BindImmediates &&
               x86detail::dwordMove(Word, Opcode, Rex)) {
      Bytes = 1;
    } else if (Opcode == 0x0f && (Body & 0xc70000u) == 0x440000u) {
      Bytes = 4; // Include the SIB in a two-byte opcode with disp8.
    } else if (Opcode == 0xf3 && ModRM == 0xa4) {
      Bytes = 2; // REP MOVSB
    } else if (Bytes == Other) {
      if (!Cache->Wide && (Opcode & 0xf0) == 0x40)
        Bytes = 1;
      else if ((ModRM & 0xc0) == 0x40 || (ModRM & 0xc0) == 0x80)
        Bytes = 3 + ((ModRM & 7) == 4);
    }
    const uint64_t Key = IndexWord & (UINT64_MAX >> (64 - 8 * (Bytes + Rex)));
    const uint32_t Mixed = static_cast<uint32_t>(Key) * 0x9e3779b9u ^
                           static_cast<uint32_t>(Key >> 32) * 0x85ebca77u;
    const auto Probe = [&](uint32_t Hash) -> const Entry * {
      const size_t Start =
          (Hash >> (32 - Cache->IndexBits)) * limits::kX64TemplateWays;
      llvm::MutableArrayRef<Entry> Choices(Cache->Entries.get() + Start,
                                           limits::kX64TemplateWays);
      Vacant = nullptr;
      for (Entry &Slot : Choices) {
        // No reader waits for a lift. Only a published entry can be
        // inspected, and it stays immutable until every worker has joined.
        const auto Status = Slot.Status.load(std::memory_order_acquire);
        if (Status == Entry::Empty) {
          Vacant = &Slot;
          break;
        }
        if (Status == Entry::Ready &&
            Slot.matches(Word, Code, Available, Delta))
          return &Slot;
      }
      return nullptr;
    };
    // Once a bucket fills it never empties. Probe a second bucket only
    // on a full miss, without growing the shared table or moving a lift.
    const Entry *First = Probe(Mixed);
    if (First || Vacant || !Cache->Wide)
      return First;
    return Probe((Mixed ^ (Mixed >> 16)) * 0xd168aaadu);
  }

  void remember(Entry &Slot, uint64_t Word, const uint8_t *Code,
                const DecodedInsn &DI, llvm::ArrayRef<WalkOp> Ops,
                bool Floating, bool Calls, bool Intrinsic, bool WritesVector,
                uint64_t Writes) const {
    if (DI.Size > sizeof(Word) + sizeof(Slot.Tail) ||
        (!Cache->Wide && DI.Size > sizeof(Word)) || Ops.empty() ||
        Ops.size() > limits::kMaxX64TemplateOps ||
        Calls != (DI.Id == X86_INS_CALL))
      return;
    // The lift of a vector instruction depends on nothing but its bytes,
    // where no operand is relative to it.
    const bool Vector = Cache->Wide && x86detail::isVectorPrefix(Code[0]);
    if (Vector && x86detail::vectorSize(Code, DI.Size) != DI.Size)
      return;
    bool Extended = Vector;
    switch (DI.Id) {
    case X86_INS_NOP:
    case X86_INS_SETA:
    case X86_INS_SETAE:
    case X86_INS_SETB:
    case X86_INS_SETBE:
    case X86_INS_SETE:
    case X86_INS_SETG:
    case X86_INS_SETGE:
    case X86_INS_SETL:
    case X86_INS_SETLE:
    case X86_INS_SETNE:
    case X86_INS_SETNO:
    case X86_INS_SETNP:
    case X86_INS_SETNS:
    case X86_INS_SETO:
    case X86_INS_SETP:
    case X86_INS_SETS:
    case X86_INS_MOV:
    case X86_INS_MOVZX:
    case X86_INS_MOVSX:
    case X86_INS_MOVSXD:
    case X86_INS_LEA:
    case X86_INS_PUSH:
    case X86_INS_POP:
    case X86_INS_ADD:
    case X86_INS_SUB:
    case X86_INS_CMP:
    case X86_INS_TEST:
    case X86_INS_AND:
    case X86_INS_OR:
    case X86_INS_XOR:
    case X86_INS_NOT:
    case X86_INS_SHL:
    case X86_INS_SHR:
    case X86_INS_SAR:
    case X86_INS_ROL:
    case X86_INS_ROR:
    case X86_INS_IMUL:
    case X86_INS_NEG:
    case X86_INS_INC:
    case X86_INS_DEC:
      break;
    case X86_INS_CALL: {
      // A direct target, a constant slot or a PC thunk has a site-specific
      // lift. Only reuse FF /2 with a register or a register-based address.
      const uint32_t Body = Word >> ((Word & 0xf0) == 0x40 ? 8 : 0);
      const cs_x86_op &Target = DI.Raw->detail->x86.operands[0];
      if (!Cache->Wide || (Body & 0x38ff) != 0x10ff ||
          Ops.back().Opcode != NdOp::INDIR_CALL || Ops.back().NumInputs != 1 ||
          Ops.back().Inputs[0].isConst() ||
          (Target.type != X86_OP_REG &&
           (Target.type != X86_OP_MEM || Target.mem.base == X86_REG_INVALID ||
            Target.mem.base == X86_REG_RIP)))
        return;
      break;
    }
    case X86_INS_MOVSS:
    case X86_INS_MOVSD:
    case X86_INS_MOVUPS:
    case X86_INS_MOVUPD:
      // Only the 0F 10/11 moves. MOVSD can also name a string operation.
      if (!hasSSEMoveEncoding(Word, Cache->Wide))
        return;
      Extended = true;
      break;
    case X86_INS_CMOVA:
    case X86_INS_CMOVAE:
    case X86_INS_CMOVB:
    case X86_INS_CMOVBE:
    case X86_INS_CMOVE:
    case X86_INS_CMOVG:
    case X86_INS_CMOVGE:
    case X86_INS_CMOVL:
    case X86_INS_CMOVLE:
    case X86_INS_CMOVNE:
    case X86_INS_CMOVNO:
    case X86_INS_CMOVNP:
    case X86_INS_CMOVNS:
    case X86_INS_CMOVO:
    case X86_INS_CMOVP:
    case X86_INS_CMOVS:
    case X86_INS_MOVSB:
    case X86_INS_MOVDQU:
    case X86_INS_CVTSI2SD:
    case X86_INS_CVTSI2SS:
    case X86_INS_CVTSD2SS:
    case X86_INS_CVTSS2SD:
    case X86_INS_COMISS:
    case X86_INS_COMISD:
    case X86_INS_UCOMISS:
    case X86_INS_UCOMISD:
    case X86_INS_MOVAPS:
    case X86_INS_MOVAPD:
    case X86_INS_MOVDQA:
    case X86_INS_CVTTSD2SI:
    case X86_INS_CVTTSS2SI:
    case X86_INS_ADDSS:
    case X86_INS_ADDSD:
    case X86_INS_SUBSS:
    case X86_INS_SUBSD:
    case X86_INS_MULSS:
    case X86_INS_MULSD:
    case X86_INS_DIVSS:
    case X86_INS_DIVSD:
    case X86_INS_ANDPS:
    case X86_INS_ANDPD:
    case X86_INS_ORPS:
    case X86_INS_ORPD:
    case X86_INS_XORPS:
    case X86_INS_XORPD:
    case X86_INS_ENDBR64:
    case X86_INS_LEAVE:
    case X86_INS_MOVABS:
    case X86_INS_CDQE:
    case X86_INS_CDQ:
    case X86_INS_CQO:
    case X86_INS_BSWAP:
    case X86_INS_BT:
    case X86_INS_ADC:
    case X86_INS_SBB:
    case X86_INS_MUL:
    case X86_INS_XADD:
    case X86_INS_SHUFPS:
    case X86_INS_SHUFPD:
    case X86_INS_UNPCKLPS:
    case X86_INS_UNPCKLPD:
    case X86_INS_UNPCKHPD:
    case X86_INS_MOVLPS:
    case X86_INS_MOVHPS:
    case X86_INS_MOVLPD:
    case X86_INS_MOVHPD:
    case X86_INS_MOVHLPS:
    case X86_INS_MOVLHPS:
      if (!Cache->Wide)
        return;
      Extended = true;
      break;
    case X86_INS_MOVD:
    case X86_INS_MOVQ:
    case X86_INS_PXOR:
    case X86_INS_POR:
    case X86_INS_PAND:
    case X86_INS_PANDN:
    case X86_INS_PADDB:
    case X86_INS_PADDW:
    case X86_INS_PADDD:
    case X86_INS_PADDQ:
    case X86_INS_PSUBB:
    case X86_INS_PSUBW:
    case X86_INS_PSUBD:
    case X86_INS_PSUBQ:
    case X86_INS_PCMPEQB:
    case X86_INS_PCMPEQW:
    case X86_INS_PCMPEQD:
    case X86_INS_PCMPGTB:
    case X86_INS_PCMPGTW:
    case X86_INS_PCMPGTD:
    case X86_INS_PUNPCKLBW:
    case X86_INS_PUNPCKLWD:
    case X86_INS_PUNPCKLDQ:
    case X86_INS_PUNPCKLQDQ:
    case X86_INS_PUNPCKHBW:
    case X86_INS_PUNPCKHWD:
    case X86_INS_PUNPCKHDQ:
    case X86_INS_PUNPCKHQDQ:
    case X86_INS_PSHUFD:
    case X86_INS_PSHUFB:
    case X86_INS_PSLLDQ:
    case X86_INS_PSRLDQ:
    case X86_INS_PSLLW:
    case X86_INS_PSLLD:
    case X86_INS_PSLLQ:
    case X86_INS_PSRLW:
    case X86_INS_PSRLD:
    case X86_INS_PSRLQ:
    case X86_INS_PSRAW:
    case X86_INS_PSRAD:
      // Without a prefix these are MMX's, whose registers are the x87 stack's.
      if (!Cache->Wide ||
          (Code[0] != 0x66 && Code[0] != 0xf2 && Code[0] != 0xf3))
        return;
      Extended = true;
      break;
    default:
      if (!Vector)
        return;
      break;
    }
    // An EVEX displacement counts in elements or registers: only the whole
    // encoding says what it adds.
    const VariableField Field =
        Vector ? VariableField()
               : variableField(Word, DI, Ops, Extended || Calls);
    const unsigned Matched = DI.Size - Field.Bytes;
    // For a variable displacement the mask must still fit the first
    // word. A longer exact instruction uses the tail instead.
    if (Field.Bytes && Matched > sizeof(Word))
      return;
    // Starting at six bytes, the same encoding can use a different PC.
    // Only the verified memory form knows how to move such an operand.
    if (Matched > ShortBytes && !Field.Relative) {
      const cs_x86 &X = DI.Raw->detail->x86;
      for (unsigned I = 0; I < X.op_count; ++I) {
        const auto &Op = X.operands[I];
        if (Op.type == X86_OP_MEM &&
            (Op.mem.base == X86_REG_RIP || Op.mem.base == X86_REG_EIP))
          return;
      }
    }
    // String moves and floating control operations can have more than two
    // inputs. No retained operand may refer to the publishing walk's arena.
    if (Intrinsic && !Extended)
      return;
    size_t Extra = 0;
    for (const WalkOp &Op : Ops) {
      if (Op.Output.Size > 8 && DI.Id != X86_INS_IMUL && !Extended)
        return;
      if (Op.Inputs.More) {
        if (!Extended)
          return;
        Extra += Op.NumInputs - WalkOp::Operands::Inline;
      }
    }
    // A one-off immediate can otherwise occupy an immutable slot for
    // the entire read. Unless the table has slots to spare, wait for a
    // repeated tag before copying the lift. Races and tag collisions affect
    // only admission. Readers still check the complete encoding against the
    // published mask.
    const bool Long = Matched > sizeof(Word);
    const uint64_t Mask =
        Long ? UINT64_MAX : UINT64_MAX >> ((sizeof(Word) - Matched) * 8);
    const uint64_t Bytes =
        Field.Literal
            ? Entry::withLiteral(Word, Code, Matched - Field.Literal,
                                 DI.Size - Field.Literal, Field.Literal)
            : Word & Mask;
    const uint32_t Tail = Long ? llvm::support::endian::read32le(
                                     Code + DI.Size - sizeof(Slot.Tail))
                               : 0;
    const uint8_t Hash = ((Bytes ^ Tail) * 0x9e3779b97f4a7c15ULL) >> 56;
    const uint8_t Tag = Hash ? Hash : 1;
    if (Cache->NumLifts.load(std::memory_order_relaxed) >= Cache->KeptAtOnce &&
        Slot.Candidate.load(std::memory_order_relaxed) != Tag) {
      Slot.Candidate.store(Tag, std::memory_order_relaxed);
      return;
    }
    // The decoder may have raced another worker for this empty slot.
    // The loser already has its own lift and needs nothing from the winner.
    Entry::State Expected = Entry::Empty;
    if (!Slot.Status.compare_exchange_strong(Expected, Entry::Filling,
                                             std::memory_order_relaxed))
      return;
    if (Long)
      Slot.Tail = Tail;
    else
      Slot.Mask = Mask;
    Slot.Bytes = Bytes;
    Slot.Size = DI.Size;
    Slot.Field = Field;
    Slot.Floating = Floating;
    Slot.WritesVector = WritesVector;
    Slot.CallsIndirectly = Calls;
    Slot.Intrinsic = Intrinsic;
    Slot.Writes = Cache->placeOf(Writes);
    auto Copy = copy(Slot, Ops, Extra);
    if (Field.Bytes) {
      Copy[Field.Operation].Bind = Field.Immediate
                                       ? WalkOp::Binding::Immediate32
                                       : WalkOp::Binding::Displacement;
      if (Field.Relative)
        Copy.front().Bind = WalkOp::Binding::NextPC;
    }
    Slot.Status.store(Entry::Ready, std::memory_order_release);
  }

private:
  static uint64_t codeBytes(const BinaryImage &Image) {
    uint64_t Bytes = 0;
    for (const Segment *Code : Image.getExecutableSegments())
      Bytes += Code->Size;
    return Bytes;
  }

  static bool hasSSEMoveEncoding(uint64_t Word, bool Wide) {
    const uint8_t Prefix = Word;
    if (Prefix == 0x66 || Prefix == 0xf2 || Prefix == 0xf3)
      Word >>= 8;
    if (Wide && (Word & 0xf0) == 0x40)
      Word >>= 8;
    // After the mandatory prefix and optional REX, the direction bit
    // distinguishes 0F 10 from 0F 11. The full encoding is still checked.
    return (Word & 0xfeff) == 0x100f;
  }

  // Keep register destinations and comparisons separate from memory
  // updates. The latter can build the address twice, once for each access.
  // Only rebind a displacement with one address addition. If an immediate
  // follows it, the decoder must confirm the complete trailing field.
  VariableField variableField(uint64_t Word, const DecodedInsn &DI,
                              llvm::ArrayRef<WalkOp> Ops,
                              bool SingleAddress) const {
    const bool Wide = Cache->Wide;
    const bool Rex = Wide && (Word & 0xf0) == 0x40;
    const uint8_t Opcode = Word >> (Rex ? 8 : 0);
    const bool Extend =
        Opcode == 0x0f && (DI.Id == X86_INS_MOVZX || DI.Id == X86_INS_MOVSX);
    const cs_x86 &X = DI.Raw->detail->x86;
    if (Cache->BindImmediates && DI.Id == X86_INS_MOV &&
        x86detail::dwordMove(Word, Opcode, Rex)) {
      // Admit exactly the lifted COPY and the zero-extension of the
      // same register. A different immediate role, owner or extra use
      // requires a fresh lift.
      const unsigned At = 1 + Rex;
      if (DI.Size != At + 4 || X.encoding.imm_offset != At ||
          X.encoding.imm_size != 4 || X.op_count != 2 ||
          X.operands[0].type != X86_OP_REG || X.operands[0].size != 4 ||
          X.operands[1].type != X86_OP_IMM || X.operands[1].size != 4 ||
          Ops.size() != 2)
        return {};
      const auto &Move = Ops.front();
      const auto &Widen = Ops.back();
      const auto Bits = static_cast<uint32_t>(Word >> (8 * At));
      if (Move.Opcode != NdOp::COPY || Move.NumInputs != 1 ||
          Move.Inputs[0] != NdVar::cst(Bits, 4) || !Move.Output.isReg() ||
          Move.Output.Size != 4 || Widen.Opcode != NdOp::INT_ZEXT ||
          Widen.NumInputs != 1 || Widen.Inputs[0] != Move.Output ||
          Widen.Output != NdVar::reg(Move.Output.Offset, 8))
        return {};
      return {4, 0, false, 0, true};
    }
    const uint8_t Literal =
        Wide && (DI.Id == X86_INS_MOV || DI.Id == X86_INS_CMP)
            ? x86detail::trailingLiteral(Opcode, X.modrm)
            : 0;
    if (!x86detail::hasSingleAddress(Opcode) && !Extend && !SingleAddress &&
        !Literal)
      return {};
    if (Literal && (X.encoding.imm_size != Literal ||
                    X.encoding.imm_offset + Literal != DI.Size))
      return {};
    const uint8_t Bytes = X.encoding.disp_size;
    if (!X.disp || (Bytes != 1 && Bytes != 4) || !X.encoding.disp_offset ||
        X.encoding.disp_offset + Bytes + Literal != DI.Size)
      return {};
    const bool Relative = (X.modrm & 0xc7) == 5;
    if (Relative) {
      if (!Wide)
        return {};
      const WalkOp &Base = Ops.front();
      if (Base.Opcode != NdOp::COPY || Base.NumInputs != 1 ||
          Base.Inputs[0] != NdVar::address(DI.Addr + DI.Size, 8))
        return {};
    } else if (!(X.modrm & 0xc0))
      return {};
    VariableField Field;
    for (size_t I = 0; I < Ops.size(); ++I) {
      const WalkOp &Op = Ops[I];
      if (Op.Opcode == NdOp::INT_ADD && Op.Output.isTemp() &&
          Op.NumInputs == 2 && Op.Inputs[0] == Op.Output &&
          Op.Inputs[1] ==
              NdVar::scalar(static_cast<uint64_t>(X.disp), Wide ? 8 : 4)) {
        if (Field.Bytes)
          return {};
        Field = {Bytes, static_cast<uint8_t>(I), Relative, Literal};
      }
    }
    return Field;
  }

  // Reserve storage once per published lift, including any operands
  // beyond its inline pairs. Readers never touch the allocator.
  llvm::MutableArrayRef<WalkOp> copy(Entry &Slot, llvm::ArrayRef<WalkOp> Ops,
                                     size_t Extra = 0) const {
    static_assert(limits::kMaxX64TemplateOps <= UINT8_MAX);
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

#endif // NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H
