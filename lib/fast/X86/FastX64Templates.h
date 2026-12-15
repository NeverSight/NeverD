//===- FastX64Templates.h - Short x86 instruction reuse ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared x86 and x64 scalar lifts and direct transfers.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H
#define NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H

#include "../FastOperation.h"

#include "neverd/decode/Decoder.h"
#include "neverd/fast/Limits.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <memory>
#include <vector>

namespace neverd::fast {

namespace x86detail {

// Unprefixed opcode after an optional REX. MOV, LEA, MOVSXD, CMP and
// TEST have one address. For the other arithmetic families only the
// forms with the direction bit set write a register.
constexpr bool hasSingleAddress(uint8_t Opcode) {
  return (Opcode & 0xfc) == 0x88 || Opcode == 0x8d || Opcode == 0x63 ||
         (Opcode & 0xfc) == 0x38 || (Opcode & 0xfe) == 0x84 ||
         (Opcode < 0x40 && (Opcode & 6) == 2);
}

} // namespace x86detail

/// One reading uses one decoder configuration and one immutable image.
/// Its workers share immutable lifts. Each walk binds its own targets.
/// Only successful fallthroughs without per-site state enter the table. A plain
/// entry matches all bytes and excludes instruction-pointer operands.
/// A single memory access can match through the ModRM and SIB and
/// rebind its displacement and next PC. Neither form uses the x87 stack.
class X64Templates {
public:
  struct Displacement {
    uint8_t Bytes = 0;
    uint8_t Add = 0;
    bool Relative = false;
  };

  struct Entry {
    uint64_t Bytes = 0;
    uint64_t Mask = 0;
    enum State : uint8_t { Empty, Filling, Ready };
    std::atomic<State> Status = Empty;
    uint16_t Size = 0;
    Displacement Field;
    std::atomic<uint8_t> Candidate{0};
    std::vector<WalkOp> Ops;

    bool matches(uint64_t Word, const uint8_t *Code, size_t Available,
                 int64_t &Delta) const {
      if (!Size || (Word & Mask) != Bytes || Size > Available)
        return false;
      if (!Field.Bytes)
        return true;
      const uint8_t *At = Code + Size - Field.Bytes;
      Delta = Field.Bytes == 1
                  ? static_cast<int8_t>(*At)
                  : static_cast<int32_t>(llvm::support::endian::read32le(At));
      // A zero displacement omits the addition in computeEA.
      return Delta != 0;
    }

    void rebind(llvm::MutableArrayRef<WalkOp> Copy, va_t Next,
                int64_t Delta) const {
      Copy[Field.Add].Inputs[1].Offset = static_cast<uint64_t>(Delta);
      Copy[Field.Add].Bind = WalkOp::Binding::None;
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
    explicit Storage(bool Wide)
        : IndexBits(Wide ? limits::kX64TemplateIndexBits
                         : limits::kX86TemplateIndexBits),
          Entries(std::make_unique<Entry[]>(scalarCount() + X64ControlSlots)),
          Controls(Entries.get() + scalarCount()), Wide(Wide) {}

    size_t scalarCount() const {
      return (size_t{1} << IndexBits) * limits::kX64TemplateWays;
    }

    const unsigned IndexBits;
    std::unique_ptr<Entry[]> Entries;
    Entry *const Controls;
    const bool Wide;
  };
  using Table = std::shared_ptr<Storage>;

  // The owner initializes shared storage under the walk storage lock.
  // A standalone explorer allocates its own table on its first walk.
  void enable(const BinaryImage &Image, const size_t *Budget,
              Table *Shared = nullptr) {
    if ((Image.Arch != Arch::X64 && Image.Arch != Arch::X86) || Budget ||
        Image.IsRelocatable || !Image.I386GOTPCFields.empty() ||
        !Image.AmbiguousI386GOTPCFields.empty() ||
        !Image.AmbiguousI386GOTOFFFields.empty())
      return;
    const bool Wide = Image.Arch == Arch::X64;
    Table &Owner = Shared ? *Shared : Local;
    if (!Owner)
      Owner = std::make_shared<Storage>(Wide);
    if (Owner->Wide != Wide)
      return;
    Cache = Owner.get();
    if (Shared)
      Published = Owner;
  }
  /// Only workers of the same reading can retain operations by reference.
  const Table &published() const { return Published; }
  bool enabled() const { return Cache != nullptr; }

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

    void remember(const DecodedInsn &DI, llvm::ArrayRef<WalkOp> Lifted) const {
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
        if (Op.Inputs.More || Op.Addr != DI.Addr ||
            (&Op != &Last && !Op.Output.isTemp()))
          return;
      Entry::State Expected = Entry::Empty;
      if (!Slot->Status.compare_exchange_strong(Expected, Entry::Filling,
                                                std::memory_order_relaxed))
        return;
      Slot->Ops.assign(Lifted.begin(), Lifted.end());
      if (Size != 1)
        Slot->Ops.back().Bind = WalkOp::Binding::Target;
      Slot->Status.store(Entry::Ready, std::memory_order_release);
    }
  };

  /// No prefixes, indirect operands or return adjustments. In particular,
  /// a call with displacement zero materializes the PC instead of calling.
  Control control(const uint8_t *Bytes, size_t Available, va_t At) {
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
  /// that the original lift proved replaceable. Short tails use the decoder.
  static constexpr unsigned ShortBytes = 5;
  static uint64_t word(const uint8_t *Code, size_t Available) {
    if (Available >= sizeof(uint64_t))
      return llvm::support::endian::read64le(Code);
    // Two overlapping loads cover a five to seven byte tail.
    const size_t At = Available - sizeof(uint32_t);
    return llvm::support::endian::read32le(Code) |
           (uint64_t(llvm::support::endian::read32le(Code + At)) << (At * 8));
  }
  const Entry *lookup(uint64_t Word, const uint8_t *Code, size_t Available,
                      int64_t &Delta, Entry *&Vacant) const {
    // Distinguish immediates, but keep rebindable displacements out of
    // the key. Avoid hashing the instruction after a push or pop.
    const bool Rex = Cache->Wide && (Word & 0xf0) == 0x40;
    const uint32_t Body = static_cast<uint32_t>(Word >> (Rex ? 8 : 0));
    const uint8_t Opcode = Body;
    const uint8_t ModRM = Body >> 8;
    // The opcode decides which bytes can distinguish two lifts. Only
    // address forms and the remaining ModR/M families depend on byte two.
    enum : uint8_t { Address = 0, Other = 2 };
    static constexpr auto Widths = [] {
      std::array<uint8_t, 256> Table{};
      for (unsigned Op = 0; Op < Table.size(); ++Op) {
        if ((Op & 0xf0) == 0x50 || Op == 0x90)
          Table[Op] = 1;
        else if ((Op & 0xf8) == 0xb8 || Op == 0x81 || Op == 0xc7 ||
                 Op == 0x68 || Op == 0xa9 || (Op < 0x40 && (Op & 7) == 5))
          Table[Op] = 5;
        // Distinguish the opcode and register of common prefixed moves.
        else if (Op == 0xf2 || Op == 0xf3 || Op == 0x66)
          Table[Op] = 4;
        else if (x86detail::hasSingleAddress(Op))
          Table[Op] = Address;
        else if (Op == 0x83 || Op == 0x0f || Op == 0xc1 || Op == 0x69)
          Table[Op] = 3;
        else
          Table[Op] = Other;
      }
      return Table;
    }();
    unsigned Bytes = Widths[Opcode];
    if (Bytes == Address)
      Bytes = 2 + ((ModRM & 0xc0) != 0xc0 && (ModRM & 7) == 4);
    else if (Bytes == Other) {
      if (!Cache->Wide && (Opcode & 0xf0) == 0x40)
        Bytes = 1;
      else if ((ModRM & 0xc0) == 0x40 || (ModRM & 0xc0) == 0x80)
        Bytes = 3 + ((ModRM & 7) == 4);
    }
    const uint64_t Key = Word & (UINT64_MAX >> (64 - 8 * (Bytes + Rex)));
    const uint32_t Mixed = static_cast<uint32_t>(Key) * 0x9e3779b9u ^
                           static_cast<uint32_t>(Key >> 32) * 0x85ebca77u;
    const size_t Start =
        (Mixed >> (32 - Cache->IndexBits)) * limits::kX64TemplateWays;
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
      if (Status == Entry::Ready && Slot.matches(Word, Code, Available, Delta))
        return &Slot;
    }
    return nullptr;
  }

  void remember(Entry &Slot, uint64_t Word, const DecodedInsn &DI,
                llvm::ArrayRef<WalkOp> Ops) const {
    if (DI.Size > sizeof(Word) || Ops.empty() ||
        Ops.size() > limits::kMaxX64TemplateOps)
      return;
    bool SSEMoveForm = false;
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
    case X86_INS_MOVSS:
    case X86_INS_MOVSD:
    case X86_INS_MOVUPS:
    case X86_INS_MOVUPD:
      // Only the 0F 10/11 moves. MOVSD can also name a string operation.
      if (!hasSSEMoveEncoding(Word, Cache->Wide))
        return;
      SSEMoveForm = true;
      break;
    default:
      return;
    }
    const Displacement Field =
        displacement(Word, DI, Ops, Cache->Wide, SSEMoveForm);
    const unsigned Matched = DI.Size - Field.Bytes;
    // Starting at six bytes, the same encoding can use a different PC.
    // Only the verified memory form knows how to move such an operand.
    if (Matched > ShortBytes) {
      const cs_x86 &X = DI.Raw->detail->x86;
      for (unsigned I = 0; I < X.op_count; ++I) {
        const auto &Op = X.operands[I];
        if (Op.type == X86_OP_MEM &&
            (Op.mem.base == X86_REG_RIP || Op.mem.base == X86_REG_EIP))
          return;
      }
    }
    // A third operand belongs to the walk's arena. All retained inputs
    // must be owned by the copy and no operation may need a second PC.
    // Only a lane move or a widened integer product may exceed one word.
    // In particular, do not omit the classification of x87 or wide bitwise
    // operations that mark the function as using floating point.
    for (const WalkOp &Op : Ops)
      if (Op.Inputs.More || Op.Addr != DI.Addr ||
          (Op.Output.Size > 8 && DI.Id != X86_INS_IMUL && !SSEMoveForm))
        return;
    // A one-off immediate can otherwise occupy an immutable slot for
    // the entire read. Wait for a repeated tag before copying the lift.
    // Races and tag collisions affect only admission. Readers still check
    // the complete encoding against the published mask.
    const uint64_t Mask = UINT64_MAX >> ((sizeof(Word) - Matched) * 8);
    const uint64_t Bytes = Word & Mask;
    const uint8_t Hash = (Bytes * 0x9e3779b97f4a7c15ULL) >> 56;
    const uint8_t Tag = Hash ? Hash : 1;
    if (Slot.Candidate.load(std::memory_order_relaxed) != Tag) {
      Slot.Candidate.store(Tag, std::memory_order_relaxed);
      return;
    }
    // The decoder may have raced another worker for this empty slot.
    // The loser already has its own lift and needs nothing from the winner.
    Entry::State Expected = Entry::Empty;
    if (!Slot.Status.compare_exchange_strong(Expected, Entry::Filling,
                                             std::memory_order_relaxed))
      return;
    Slot.Mask = Mask;
    Slot.Bytes = Bytes;
    Slot.Size = DI.Size;
    Slot.Field = Field;
    Slot.Ops.assign(Ops.begin(), Ops.end());
    if (Field.Bytes) {
      Slot.Ops[Field.Add].Bind = WalkOp::Binding::Displacement;
      if (Field.Relative)
        Slot.Ops.front().Bind = WalkOp::Binding::NextPC;
    }
    Slot.Status.store(Entry::Ready, std::memory_order_release);
  }

private:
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
  // Only rebind a trailing displacement with one address addition.
  static Displacement displacement(uint64_t Word, const DecodedInsn &DI,
                                   llvm::ArrayRef<WalkOp> Ops, bool Wide,
                                   bool SSEMoveForm) {
    const bool Rex = Wide && (Word & 0xf0) == 0x40;
    const uint8_t Opcode = Word >> (Rex ? 8 : 0);
    const bool Extend =
        Opcode == 0x0f && (DI.Id == X86_INS_MOVZX || DI.Id == X86_INS_MOVSX);
    if (!x86detail::hasSingleAddress(Opcode) && !Extend && !SSEMoveForm)
      return {};
    const cs_x86 &X = DI.Raw->detail->x86;
    const uint8_t Bytes = X.encoding.disp_size;
    if (!X.disp || (Bytes != 1 && Bytes != 4) ||
        X.encoding.disp_offset + Bytes != DI.Size)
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
    Displacement Field;
    for (size_t I = 0; I < Ops.size(); ++I) {
      const WalkOp &Op = Ops[I];
      if (Op.Opcode == NdOp::INT_ADD && Op.Output.isTemp() &&
          Op.NumInputs == 2 && Op.Inputs[0] == Op.Output &&
          Op.Inputs[1] ==
              NdVar::scalar(static_cast<uint64_t>(X.disp), Wide ? 8 : 4)) {
        if (Field.Bytes)
          return {};
        Field = {Bytes, static_cast<uint8_t>(I), Relative};
      }
    }
    return Field;
  }

  Table Local, Published;
  Storage *Cache = nullptr;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H
