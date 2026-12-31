//===- Arithmetic.h - SPU packed arithmetic effects ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Translate the least-significant-byte-first LowIR representation into
/// SPU slice order. Commit the result and FPSCR together after evaluation.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_SPU_ARITHMETIC_H
#define NEVERD_LIB_IR_LOW_SPU_ARITHMETIC_H

#include "DoubleArithmetic.h"
#include "Estimates.h"
#include "SingleArithmetic.h"

#include "neverd/decode/SPU/Instruction.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <cstdint>

namespace neverd::spu {

using Quadword = std::array<uint8_t, kQuadwordBytes>;
using ArithmeticInputs = std::array<Quadword, 3>;

inline bool evaluateArithmetic(const Effect &E,
                               const ArithmeticInputs &Operands,
                               Quadword &Result,
                               llvm::MutableArrayRef<uint8_t> Status) {
  namespace endian = llvm::support::endian;
  if (Status.size() != kQuadwordBytes)
    return false;
  if (E.Id == Intrinsic::SPUReciprocalEstimate ||
      E.Id == Intrinsic::SPURootEstimate) {
    // The four DBZ bits are together in the low FPSCR word. Slot
    // zero is the high word of the register and sets bit 116.
    uint32_t Flags = endian::read32le(Status.data());
    for (unsigned I = 0; I < kQuadwordBytes / kWordBytes; ++I) {
      const unsigned Offset = I * kWordBytes;
      const auto A = endian::read32le(Operands[0].data() + Offset);
      const auto Value =
          estimate::evaluate(A, E.Id == Intrinsic::SPURootEstimate);
      if ((A & 0x7f800000u) == 0)
        Flags |= 0x100u << I;
      endian::write32le(Result.data() + Offset, Value);
    }
    endian::write32le(Status.data(), Flags);
    return true;
  }
  if (E.LaneBytes == kWordBytes) {
    for (unsigned Offset = 0; Offset < kQuadwordBytes; Offset += kWordBytes) {
      auto read = [&](unsigned I) {
        return endian::read32le(Operands[I].data() + Offset);
      };
      const auto R = evaluateSingle(E.Id, read(0), read(1), read(2));
      if (!R)
        return false;
      endian::write32le(Result.data() + Offset, R->Bits);
      auto *Slot = Status.data() + Offset;
      endian::write32le(Slot, endian::read32le(Slot) | R->Flags);
    }
    return true;
  }

  if (E.LaneBytes != sizeof(uint64_t))
    return false;
  const auto Control =
      endian::read32le(Status.data() + kQuadwordBytes - kWordBytes);
  for (unsigned I = 0; I < kQuadwordBytes / sizeof(uint64_t); ++I) {
    const unsigned Offset = kQuadwordBytes - (I + 1) * sizeof(uint64_t);
    auto read = [&](unsigned J) {
      return endian::read64le(Operands[J].data() + Offset);
    };
    const auto R = evaluateDouble(E.Id, read(0), read(1), read(2),
                                  (Control >> (10 - 2 * I)) & 3);
    if (!R)
      return false;
    endian::write64le(Result.data() + Offset, R->Bits);
    auto *Slot = Status.data() + (2 - I) * kWordBytes;
    endian::write32le(Slot, endian::read32le(Slot) | R->Flags);
  }
  return true;
}

} // namespace neverd::spu

#endif // NEVERD_LIB_IR_LOW_SPU_ARITHMETIC_H
