//===- FastX64Templates.h - Short x86 instruction reuse ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared x86 scalar lifts and worker-local x64 direct transfers.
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
#include <cstdint>
#include <memory>
#include <vector>

namespace neverd::fast {

/// One reading uses one decoder configuration and one immutable image.
/// Its workers share scalar lifts. Control transfers stay with the worker.
/// Only successful integer fallthroughs enter the scalar table. A plain
/// entry matches all bytes and excludes instruction-pointer operands.
/// On x64 a single memory access can match through the ModRM and SIB and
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
      if (Field.Relative)
        Copy.front().Inputs[0].Offset = Next;
    }
  };

  static constexpr size_t Slots =
      (size_t{1} << limits::kX64TemplateIndexBits) * limits::kX64TemplateWays;
  static_assert(limits::kX86TemplateIndexBits <= limits::kX64TemplateIndexBits);
  struct Storage {
    explicit Storage(bool Wide)
        : IndexBits(Wide ? limits::kX64TemplateIndexBits
                         : limits::kX86TemplateIndexBits),
          Entries(std::make_unique<Entry[]>((size_t{1} << IndexBits) *
                                            limits::kX64TemplateWays)),
          Wide(Wide) {}

    const unsigned IndexBits;
    std::unique_ptr<Entry[]> Entries;
    const bool Wide;
  };
  using Table = std::shared_ptr<Storage>;

  // The owner initializes shared storage under the walk storage lock.
  // A standalone explorer allocates its own table on its first walk.
  void enable(const BinaryImage &Image, const size_t *Budget,
              Table *Shared = nullptr) {
    if ((Image.Arch != Arch::X64 && Image.Arch != Arch::X86) || Budget ||
        Image.IsRelocatable)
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
  bool controlsEnabled() const { return Cache && Cache->Wide; }

  /// Each plain transfer opcode has one lift. Its only variable operand
  /// is the destination of the final operation. Keep all control decisions
  /// (function ownership, nonreturning calls) local to the new occurrence.
  struct Control {
    std::vector<WalkOp> *Ops = nullptr;
    va_t Target = InvalidVA;
    uint16_t Size = 0;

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
                 !Last.NumInputs || Last.Inputs[0] != NdVar::cst(Target, 8)) {
        return;
      }
      for (const WalkOp &Op : Lifted)
        if (Op.Inputs.More || Op.Addr != DI.Addr ||
            (&Op != &Last && !Op.Output.isTemp()))
          return;
      Ops->assign(Lifted.begin(), Lifted.end());
    }
  };

  /// No prefixes, indirect operands or return adjustments. In particular,
  /// a call with displacement zero materializes the PC instead of calling.
  Control control(const uint8_t *Bytes, size_t Available, va_t At) {
    const uint8_t Op = Bytes[0];
    if (Op == 0xc3)
      return {&Return, InvalidVA, 1};
    if ((Op & 0xf0) == 0x70 || Op == 0xeb) {
      if (Available < 2)
        return {};
      return {Op == 0xeb ? &Jump8 : &Conditional8[Op & 15],
              At + 2 + static_cast<int8_t>(Bytes[1]), 2};
    }
    if (Op == 0xe8 || Op == 0xe9) {
      if (Available < 5)
        return {};
      const int32_t Delta = llvm::support::endian::read32le(Bytes + 1);
      if (Op == 0xe8 && !Delta)
        return {};
      return {Op == 0xe8 ? &Call : &Jump32, At + 5 + Delta, 5};
    }
    if (Op == 0x0f && Available >= 6 && (Bytes[1] & 0xf0) == 0x80) {
      const int32_t Delta = llvm::support::endian::read32le(Bytes + 2);
      return {&Conditional32[Bytes[1] & 15], At + 6 + Delta, 6};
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
    unsigned Bytes = 2;
    if ((Opcode & 0xf0) == 0x50 || (!Cache->Wide && (Opcode & 0xf0) == 0x40))
      Bytes = 1;
    else if ((Opcode & 0xf8) == 0xb8 || Opcode == 0x81 || Opcode == 0xc7 ||
             Opcode == 0x68 || Opcode == 0xa9 ||
             (Opcode < 0x40 && (Opcode & 7) == 5))
      Bytes = 5;
    else if (singleAddress(Opcode))
      Bytes = 2 + ((ModRM & 0xc0) != 0xc0 && (ModRM & 7) == 4);
    else if (Opcode == 0x83 || Opcode == 0x0f || Opcode == 0xc1 ||
             Opcode == 0x69)
      Bytes = 3;
    else if ((ModRM & 0xc0) == 0x40 || (ModRM & 0xc0) == 0x80)
      Bytes = 3 + ((ModRM & 7) == 4);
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

  /// The loader can give identical fields different meanings at different
  /// sites. Leave those instructions to the ordinary relocation reader.
  static bool hasFields(const BinaryImage &Image, va_t At, unsigned Size) {
    const auto Overlaps = [&](const auto &Fields) {
      if (Fields.empty() || At > Fields.rbegin()->first ||
          At + Size <= Fields.begin()->first)
        return false;
      const auto It = Fields.lower_bound(At);
      return It != Fields.end() && It->first - At < Size;
    };
    return Overlaps(Image.CodeAddressRelocOperands) ||
           Overlaps(Image.DataAddressRelocOperands);
  }

  void remember(Entry &Slot, uint64_t Word, const DecodedInsn &DI,
                llvm::ArrayRef<WalkOp> Ops) const {
    if (DI.Size > sizeof(Word) || Ops.empty() ||
        Ops.size() > limits::kMaxX64TemplateOps)
      return;
    switch (DI.Id) {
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
    default:
      return;
    }
    const Displacement Field =
        Cache->Wide ? displacement(Word, DI, Ops) : Displacement{};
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
    for (const WalkOp &Op : Ops)
      if (Op.Inputs.More || Op.Addr != DI.Addr || Op.Output.Size > 8)
        return;
    // The decoder may have raced another worker for this empty slot.
    // The loser already has its own lift and needs nothing from the winner.
    Entry::State Expected = Entry::Empty;
    if (!Slot.Status.compare_exchange_strong(Expected, Entry::Filling,
                                             std::memory_order_relaxed))
      return;
    Slot.Mask = UINT64_MAX >> ((sizeof(Word) - Matched) * 8);
    Slot.Bytes = Word & Slot.Mask;
    Slot.Size = DI.Size;
    Slot.Field = Field;
    Slot.Ops.assign(Ops.begin(), Ops.end());
    Slot.Status.store(Entry::Ready, std::memory_order_release);
  }

private:
  // Unprefixed opcode after an optional REX. MOV, LEA, MOVSXD, CMP and
  // TEST have one address. For the other arithmetic families only the
  // forms with the direction bit set write a register.
  static bool singleAddress(uint8_t Opcode) {
    return (Opcode & 0xfc) == 0x88 || Opcode == 0x8d || Opcode == 0x63 ||
           (Opcode & 0xfc) == 0x38 || (Opcode & 0xfe) == 0x84 ||
           (Opcode < 0x40 && (Opcode & 6) == 2);
  }

  // Keep register destinations and comparisons separate from memory
  // updates. The latter can build the address twice, once for each access.
  // Only rebind a trailing displacement with one address addition.
  static Displacement displacement(uint64_t Word, const DecodedInsn &DI,
                                   llvm::ArrayRef<WalkOp> Ops) {
    const bool Rex = (Word & 0xf0) == 0x40;
    const uint8_t Opcode = Word >> (Rex ? 8 : 0);
    const bool Extend =
        Opcode == 0x0f && (DI.Id == X86_INS_MOVZX || DI.Id == X86_INS_MOVSX);
    if (!singleAddress(Opcode) && !Extend)
      return {};
    const cs_x86 &X = DI.Raw->detail->x86;
    const uint8_t Bytes = X.encoding.disp_size;
    if (!X.disp || (Bytes != 1 && Bytes != 4) ||
        X.encoding.disp_offset + Bytes != DI.Size)
      return {};
    const bool Relative = (X.modrm & 0xc7) == 5;
    if (Relative) {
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
          Op.Inputs[1] == NdVar::scalar(static_cast<uint64_t>(X.disp), 8)) {
        if (Field.Bytes)
          return {};
        Field = {Bytes, static_cast<uint8_t>(I), Relative};
      }
    }
    return Field;
  }

  Table Local, Published;
  Storage *Cache = nullptr;
  std::vector<WalkOp> Return, Call, Jump8, Jump32;
  std::array<std::vector<WalkOp>, 16> Conditional8, Conditional32;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H
