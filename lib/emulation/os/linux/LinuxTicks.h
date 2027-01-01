//===- LinuxTicks.h - Linux kernel tick rate --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXTICKS_H
#define NEVERD_EMULATION_LINUXTICKS_H

#include <cstdint>

namespace neverd::emulation::linux_model {
/// SHIFT_HZ in include/linux/jiffies.h.
constexpr bool validTickHz(uint64_t Hz) { return 12 <= Hz && Hz < 12288; }

/// TICK_NSEC, rounded to the nearest nanosecond.
constexpr uint64_t tickNanoseconds(uint64_t Hz) {
  return (1000000000 + Hz / 2) / Hz;
}
} // namespace neverd::emulation::linux_model
#endif
