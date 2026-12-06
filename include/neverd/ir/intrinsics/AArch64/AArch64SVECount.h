//===- AArch64SVECount.h - Physical SVE count operands ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode count instructions whose operands include physical scalable state
/// or a saturating integer update. A scalar result is bound to a GPR. Vector
/// updates read and write the encoded Z register.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64SVECOUNT_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64SVECOUNT_H

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::aarch64_sve {

enum class CountForm {
  PredicatePopulation,
  CounterPopulation,
  PredicateAdjustment,
  PatternAdjustment
};

/// SME2 PTRUE PN8..PN15 initializes a physical predicate-as-counter.
constexpr bool isPtrueCounter(uint64_t Word) {
  return (Word & ~UINT64_C(0x00c00007)) == 0x25207810;
}

struct CountInstruction {
  uint32_t Word;
  CountForm Form;
  bool Vector = false;
  bool Saturating = false;
  bool Unsigned = false;
  bool Decrement = false;
  bool Narrow = false;

  bool readsScalar() const {
    return !Vector && (Form == CountForm::PredicateAdjustment ||
                       Form == CountForm::PatternAdjustment);
  }
  bool usesPhysicalState() const {
    return Vector || Form != CountForm::PatternAdjustment;
  }
  bool hasShape(bool VectorOperation, unsigned Inputs, unsigned OutputBytes,
                unsigned WordBytes, unsigned ScalarBytes) const {
    return Vector == VectorOperation && WordBytes == sizeof(uint32_t) &&
           OutputBytes == (Vector ? 0u : sizeof(uint64_t)) &&
           Inputs == 1u + readsScalar() &&
           (!readsScalar() || ScalarBytes == (Narrow ? 4u : 8u));
  }
  unsigned reg() const { return Word & 31; }
  std::string assembly(bool GNU = false) const;
};

inline constexpr char kMalformedCount[] =
    "malformed AArch64 SVE count operands";

inline std::optional<CountInstruction> decodeCount(uint64_t Encoding) {
  if (Encoding > UINT32_MAX)
    return std::nullopt;
  const auto Word = static_cast<uint32_t>(Encoding);
  if ((Word & 0xff3fc200) == 0x25208000)
    return CountInstruction{Word, CountForm::PredicatePopulation};
  if ((Word & 0xff3ffb00) == 0x25208300)
    return CountInstruction{Word, CountForm::CounterPopulation};

  const bool ByteElement = ((Word >> 22) & 3) == 0;
  if ((Word & 0xff38f200) == 0x25288000) {
    const unsigned Op = (Word >> 16) & 7;
    const bool Vector = !(Word & (1u << 11));
    const bool Wide = Word & (1u << 10);
    if (Op >= 6 || (Wide && (Vector || Op >= 4)) || (Vector && ByteElement))
      return std::nullopt;
    // Opcodes 0..3 select signed/unsigned saturating INC/DEC, 4..5
    // select the wrapping pair. Only scalar saturation has a W input.
    const bool Saturating = Op < 4;
    return CountInstruction{.Word = Word,
                            .Form = CountForm::PredicateAdjustment,
                            .Vector = Vector,
                            .Saturating = Saturating,
                            .Unsigned = Saturating && (Op & 1),
                            .Decrement =
                                Saturating ? bool(Op & 2) : bool(Op & 1),
                            .Narrow = !Vector && Saturating && !Wide};
  }
  const uint32_t Kind = Word & 0xff20f000;
  const bool Vector = Kind == 0x0420c000;
  if (!Vector && Kind != 0x0420f000)
    return std::nullopt;
  const unsigned Op = (Word >> 10) & 3;
  // In the vector class bit 20 selects wrapping arithmetic. In the
  // saturating scalar class it selects the X input instead of W.
  const bool Wide = Word & (1u << 20);
  const bool Saturating = !Vector || !Wide;
  if (Vector && (ByteElement || (!Saturating && Op >= 2)))
    return std::nullopt;
  return CountInstruction{.Word = Word,
                          .Form = CountForm::PatternAdjustment,
                          .Vector = Vector,
                          .Saturating = Saturating,
                          .Unsigned = Saturating && (Op & 1),
                          .Decrement = Saturating ? bool(Op & 2) : bool(Op & 1),
                          .Narrow = !Vector && !Wide};
}

} // namespace neverd::aarch64_sve

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64SVECOUNT_H
