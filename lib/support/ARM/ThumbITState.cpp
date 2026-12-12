//===- ThumbITState.cpp - Addressed Thumb IT conditions ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/ARM/ThumbITState.h"

#include "neverd/support/BinaryEncoding.h"

#include <bit>

namespace neverd {

namespace {
/// The Thumb NOP a decoder spends the places of an IT block on.
constexpr std::array<uint8_t, 2> kThumbNop = {0x00, 0xbf};
/// The most places Capstone's IT state holds: two stacked IT blocks.
constexpr uint8_t kThumbITStatePlaces = 8;

/// How many instructions the Thumb IT instruction \p IT governs: its mask's
/// set bit above the trailing zeros ends the block.
uint8_t thumbITLength(const std::array<uint8_t, 2> &IT) {
  const unsigned Mask = IT[0] & 0xf;
  return Mask ? uint8_t(4 - std::countr_zero(Mask)) : 0;
}

/// The size of the Thumb instruction whose first halfword is \p First: a
/// halfword with bits [15:11] 0b11101, 0b11110 or 0b11111 starts a 32-bit
/// instruction, any other is a 16-bit one.
unsigned thumbInstructionSize(uint16_t First) {
  return (First >> 11) >= 0b11101 ? 4 : 2;
}

} // namespace

// Capstone keeps a Thumb IT block's conditions in the handle and spends one
// on each instruction it decodes, at whatever address.  A decode that leaves
// a block midway and resumes elsewhere would give the instructions there the
// rest of its conditions, and a governed instruction decoded after that would
// get none: the CFG builder ends a block at a predicated memory access and
// takes up the instruction after it later.  So a decode that does not
// continue the handle's block first spends what is left of it on NOPs, and
// one at an instruction this decoder saw an IT govern replays that IT up to
// the instruction's place.  Every instruction a valid block holds spends one
// place; the ARMv8 forms Capstone decodes without spending one (VSEL, the
// crypto and v8 NEON forms) are unpredictable inside a block.
bool ThumbITState::decode(csh Handle, cs_insn *InsnBuf, const uint8_t *Bytes,
                          size_t Len, va_t Addr) {
  // Only the handle state survives a synthetic decode.
  const auto Step = [&](const std::array<uint8_t, 2> &Encoded) {
    const uint8_t *Code = Encoded.data();
    size_t Remaining = Encoded.size();
    uint64_t PC = 0;
    cs_disasm_iter(Handle, &Code, &Remaining, &PC, InsnBuf);
  };
  // A failed decode may or may not have spent a place. A nested IT can
  // leave two blocks in the handle. Drain both without publishing a step.
  const auto DiscardBlock = [&] {
    for (uint8_t Spent = 0; Spent < kThumbITStatePlaces; ++Spent)
      Step(kThumbNop);
    resetHandle();
  };
  const bool Straight = LastEnd == Addr;
  if (Pending && Addr != Next)
    for (; Pending; --Pending)
      Step(kThumbNop);
  std::optional<ITPlace> Place;
  if (Pending) {
    Place = NextPlace;
  } else if (const auto Found = Places.find(Addr); Found != Places.end()) {
    if (Straight) {
      // Straight after an instruction that leaves no block open, no IT
      // governs this address, whatever a decode elsewhere recorded.
      Found->second.Refuted = true;
    } else if (!Found->second.Refuted) {
      Place = Found->second;
      Step(Place->IT);
      for (uint8_t Before = 0; Before < Place->Before; ++Before)
        Step(kThumbNop);
      Pending = thumbITLength(Place->IT) - Place->Before;
    }
  }
  InsnBuf->illegal = false;
  const uint8_t *Code = Bytes;
  size_t Remaining = Len;
  uint64_t PC = Addr;
  if (!cs_disasm_iter(Handle, &Code, &Remaining, &PC, InsnBuf)) {
    if (Pending)
      DiscardBlock();
    else
      LastEnd.reset();
    return false;
  }
  const va_t End = Addr + InsnBuf->size;
  LastEnd = End;
  // No instruction starts inside another.
  if (InsnBuf->size > 2)
    if (const auto Inside = Places.find(Addr + 2); Inside != Places.end())
      Inside->second.Refuted = true;
  if (Pending)
    --Pending;
  if (InsnBuf->id == ARM_INS_IT) {
    // An IT inside an IT block is unpredictable.
    if (Place) {
      DiscardBlock();
      return false;
    }
    Place = ITPlace{Addr, {InsnBuf->bytes[0], InsnBuf->bytes[1]}, 0};
    Pending = thumbITLength(Place->IT);
    // Every instruction the block governs whose bytes follow, so that a
    // decode of one gets its condition whichever is decoded first.
    size_t Offset = InsnBuf->size;
    for (ITPlace Governed = *Place;
         Governed.Before < Pending && Offset + 2 <= Len; ++Governed.Before) {
      notePlace(Addr + Offset, Governed);
      Offset += thumbInstructionSize(
          readTargetEndian<uint16_t>(Bytes + Offset, /*LittleEndian=*/true));
    }
  } else if (Pending) {
    ++Place->Before;
  } else {
    return true;
  }
  Next = End;
  NextPlace = *Place;
  notePlace(End, *Place);
  return true;
}

void ThumbITState::notePlace(va_t At, const ITPlace &Place) {
  const auto [Found, Inserted] = Places.try_emplace(At, Place);
  if (Inserted || Found->second.Refuted)
    return;
  // Two IT instructions claim the address: neither decode is trusted.
  if (Found->second.ITAddr != Place.ITAddr ||
      Found->second.Before != Place.Before || Found->second.IT != Place.IT)
    Found->second.Refuted = true;
}

} // namespace neverd
