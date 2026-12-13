//===- FastX64Templates.h - Short x64 instruction reuse ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Worker-local copies of position-independent scalar x64 operations.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H
#define NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H

#include "../FastOperation.h"

#include "neverd/decode/Decoder.h"
#include "neverd/fast/Limits.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <vector>

namespace neverd::fast {

/// One explorer uses one decoder configuration and one immutable image.
/// Only successful integer fallthroughs enter this table. No instruction
/// of four bytes or less in the families below has room for an IP-relative
/// address (a ModRM byte and a disp32 after the opcode). None depends on
/// the x87 stack or consumes a following instruction.
class X64Templates {
public:
  struct Entry {
    uint32_t Bytes = 0;
    uint32_t Mask = 0;
    uint32_t Challenger = 0;
    uint16_t Size = 0;
    std::vector<WalkOp> Ops;
  };

  void enable() { Entries.resize(size_t{1} << limits::kX64TemplateIndexBits); }
  bool enabled() const { return !Entries.empty(); }

  /// The index is only a hint. A hit compares the entire encoding, including
  /// prefixes, immediates and displacement. Shorter tails use the decoder.
  Entry &slot(uint32_t Word) {
    // Include the ModRM byte of common register forms, with or without REX.
    const uint32_t Prefix = (Word & 0xf0) == 0x40 ? 0x00ffffff : 0x0000ffff;
    const uint32_t Mixed = (Word & Prefix) * 0x9e3779b9u;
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

  static void remember(Entry &Slot, uint32_t Word, const DecodedInsn &DI,
                       llvm::ArrayRef<WalkOp> Ops) {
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
    case X86_INS_NEG:
    case X86_INS_INC:
    case X86_INS_DEC:
      break;
    default:
      return;
    }
    // A stream of different field offsets should not keep replacing a
    // common instruction or copying operations that are never used again.
    const uint32_t Mask = UINT32_MAX >> ((sizeof(Word) - DI.Size) * 8);
    const uint32_t Bytes = Word & Mask;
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
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_X86_FASTX64TEMPLATES_H
