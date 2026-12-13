//===- ThumbITState.h - Addressed Thumb IT conditions -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_ARM_THUMBITSTATE_H
#define NEVERD_SUPPORT_ARM_THUMBITSTATE_H

#include "neverd/Common.h"

#include "llvm/ADT/DenseMap.h"

#include <array>
#include <capstone/capstone.h>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd {

/// Thumb IT conditions for one image and one active Capstone Thumb handle.
/// All decodes on the handle must pass through this state.
class ThumbITState {
public:
  /// Forget the governed addresses when changing images.
  void clearImage() { Places.clear(); }
  /// A possible IT predicate precludes proving unconditional execution,
  /// even for opcodes whose decoder detail omits the condition.
  bool mayBePredicated(va_t Addr) const { return Places.count(Addr); }

  /// A fresh handle carries no conditions. Retain the addresses across
  /// ARM/Thumb mode changes within the same image.
  void resetHandle() {
    Pending = 0;
    Next = 0;
    LastEnd.reset();
  }

  /// Decode one instruction with the IT state its address has, which the
  /// handle holds only while decodes run straight through an IT block.
  bool decode(csh Handle, cs_insn *InsnBuf, const uint8_t *Bytes, size_t Len,
              va_t Addr);

private:
  /// A Thumb instruction an IT instruction governs, as a decode of that IT
  /// recorded it.
  struct ITPlace {
    /// The IT instruction's address, and the instruction as encoded.
    va_t ITAddr = 0;
    std::array<uint8_t, 2> IT{};
    /// How many instructions the IT governs ahead of this one.
    uint8_t Before = 0;
    /// A decode showed that no IT governs the address, or two claim it.
    bool Refuted = false;
  };
  /// Record that the IT \p Place names governs the instruction at \p At.
  void notePlace(va_t At, const ITPlace &Place);
  /// The governed instructions this decoder has seen, by address, so that a
  /// decode that reaches one other than straight from the instruction before
  /// it can give it its condition.  Kept for the image the decoder serves.
  llvm::DenseMap<va_t, ITPlace> Places;
  /// The place a decode at Next continues, while the handle holds
  /// Pending more places of an IT block.
  ITPlace NextPlace;
  va_t Next = 0;
  /// The address after the instruction the handle decoded last, if the last
  /// decode succeeded.
  std::optional<va_t> LastEnd;
  uint8_t Pending = 0;
};

} // namespace neverd

#endif // NEVERD_SUPPORT_ARM_THUMBITSTATE_H
