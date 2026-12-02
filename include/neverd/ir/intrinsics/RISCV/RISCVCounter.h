//===- RISCVCounter.h - RISC-V counter observations      -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_RISCV_RISCVCOUNTER_H
#define NEVERD_IR_INTRINSICS_RISCV_RISCVCOUNTER_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <array>
#include <optional>

namespace neverd::riscv {
#define NEVERD_RISCV_COUNTER_FIELD(Name, Value)                                \
  inline constexpr unsigned Name = Value;
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"

struct CounterSample {
  unsigned Index;
  bool HighHalf;

  bool operator==(const CounterSample &) const = default;
};

/// Decode the unprivileged HPM CSR and reject RV32 high halves on other
/// targets.
inline std::optional<CounterSample> hpmCounter(uint64_t CSR, Arch A) {
  const uint64_t LowCSR = CSR & ~uint64_t(CounterHighBit);
  const bool High = (CSR & CounterHighBit) != 0;
  if (LowCSR < CounterCSRBase + FirstHPM || LowCSR > CounterCSRBase + LastHPM ||
      !(isRISCV32(A) || (!High && isRISCV64(A))))
    return std::nullopt;
  return CounterSample{static_cast<unsigned>(LowCSR - CounterCSRBase), High};
}

enum class Counter { Cycle, Time, Instret, Count };

struct CounterRead {
  Counter Kind;
  bool HighHalf;
  const char *Mnemonic;

  bool admits(Arch A) const {
    return isRISCV32(A) || (!HighHalf && isRISCV64(A));
  }
};

inline const CounterRead *counterRead(Intrinsic Id) {
  // Other intrinsic families occupy the gaps between the base counter IDs.
  constexpr unsigned First = static_cast<unsigned>(Intrinsic::RISCVRdcycle);
  constexpr unsigned Last = static_cast<unsigned>(Intrinsic::RISCVRdinstreth);
  static constexpr auto Reads = [] {
    std::array<CounterRead, Last - First + 1> Table{};
#define NEVERD_RISCV_COUNTER(Name, Value, Word, Kind, High, Text)              \
  Table[Value - First] = {Counter::Kind, High, Text};
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.def"
    return Table;
  }();
  const unsigned Slot = static_cast<unsigned>(Id) - First;
  if (Slot >= Reads.size() || !Reads[Slot].Mnemonic)
    return nullptr;
  return &Reads[Slot];
}
} // namespace neverd::riscv

#endif // NEVERD_IR_INTRINSICS_RISCV_RISCVCOUNTER_H
