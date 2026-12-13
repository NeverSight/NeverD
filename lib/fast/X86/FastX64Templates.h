//===- FastX64Templates.h - Short x64 instruction reuse ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Worker-local x64 scalar and direct transfer operations.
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
#include <cstdint>
#include <vector>

namespace neverd::fast {

/// One explorer uses one decoder configuration and one immutable image.
/// Only successful integer fallthroughs enter the scalar table. No instruction
/// of five bytes or less in the families below has room for an IP-relative
/// address (a ModRM byte and a disp32 after the opcode). None depends on
/// the x87 stack or consumes a following instruction.
class X64Templates {
public:
  struct Entry {
    uint64_t Bytes = 0;
    uint64_t Mask = 0;
    uint64_t Challenger = 0;
    uint16_t Size = 0;
    std::vector<WalkOp> Ops;
  };

  void enable() { Entries.resize(size_t{1} << limits::kX64TemplateIndexBits); }
  bool enabled() const { return !Entries.empty(); }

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

  /// The index is only a hint. A hit compares the entire encoding, including
  /// prefixes, immediates and displacement. Shorter tails use the decoder.
  static constexpr unsigned ScalarBytes = 5;
  Entry &slot(uint64_t Word) {
    // The same base register often accesses many fields. Mix in a short
    // displacement (also past a SIB), or the immediate of a register
    // operation. Avoid hashing the instruction after a push or pop.
    const bool Rex = (Word & 0xf0) == 0x40;
    const uint32_t Body = static_cast<uint32_t>(Word >> (Rex ? 8 : 0));
    const uint8_t Opcode = Body;
    const uint8_t ModRM = Body >> 8;
    unsigned Bytes = 2;
    if ((Opcode & 0xf0) == 0x50)
      Bytes = 1;
    else if (Opcode == 0x83 || Opcode == 0x0f)
      Bytes = 3;
    else if ((ModRM & 0xc0) == 0x40 || (ModRM & 0xc0) == 0x80)
      Bytes = 3 + ((ModRM & 7) == 4);
    const uint64_t Key = Word & (UINT64_MAX >> (64 - 8 * (Bytes + Rex)));
    const uint32_t Mixed = static_cast<uint32_t>(Key) * 0x9e3779b9u ^
                           static_cast<uint32_t>(Key >> 32) * 0x85ebca77u;
    return Entries[Mixed >> (32 - limits::kX64TemplateIndexBits)];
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

  static void remember(Entry &Slot, uint64_t Word, const DecodedInsn &DI,
                       llvm::ArrayRef<WalkOp> Ops) {
    if (DI.Size > ScalarBytes || Ops.empty() ||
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
    case X86_INS_NEG:
    case X86_INS_INC:
    case X86_INS_DEC:
      break;
    default:
      return;
    }
    // A stream of different field offsets should not keep replacing a
    // common instruction or copying operations that are never used again.
    const uint64_t Mask = UINT64_MAX >> ((sizeof(Word) - DI.Size) * 8);
    const uint64_t Bytes = Word & Mask;
    if (Slot.Size && Slot.Challenger != Bytes) {
      Slot.Challenger = Bytes;
      return;
    }
    // A third operand belongs to the walk's arena. All retained inputs
    // must be owned by the copy and no operation may need a second PC.
    for (const WalkOp &Op : Ops)
      if (Op.Inputs.More || Op.Addr != DI.Addr || Op.Output.Size > 8)
        return;
    Slot.Mask = Mask;
    Slot.Bytes = Bytes;
    Slot.Size = DI.Size;
    Slot.Ops.assign(Ops.begin(), Ops.end());
  }

private:
  std::vector<Entry> Entries;
  std::vector<WalkOp> Return, Call, Jump8, Jump32;
  std::array<std::vector<WalkOp>, 16> Conditional8, Conditional32;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H
