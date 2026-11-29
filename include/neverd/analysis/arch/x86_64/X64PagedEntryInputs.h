//===- X64PagedEntryInputs.h - Offline instruction observations -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Original-CPU inputs outside the register and ordinary paged RAM contract.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_ANALYSIS_ARCH_X86_64_X64PAGEDENTRYINPUTS_H
#define NEVERD_ANALYSIS_ARCH_X86_64_X64PAGEDENTRYINPUTS_H

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::analysis {
enum class X64PagedObservedOperation { Timestamp, ReadMSR, WriteMSR };
enum class X64PagedObservedOutcome { Completed, GeneralProtection };

/// Chronological single-step observations from the same CPU and execution.
/// Selector is ECX for MSRs and zero for RDTSC. Value is the returned 64 bits
/// for reads or the original EDX:EAX operand for a write, even on a fault.
struct X64PagedObservation {
  uint64_t PC;
  X64PagedObservedOperation Operation;
  uint32_t Selector;
  X64PagedObservedOutcome Outcome;
  uint64_t Value;
};

/// Advertised or instruction-observed behavior of the original target.
enum class X64PagedPrefetchW { Hint, Ignored, UndefinedOpcode };

struct X64PagedEntryInputs {
  /// The producer starts this cursor at the corresponding dynamic occurrence
  /// and retains it across stops. A PC or operand mismatch consumes nothing.
  llvm::ArrayRef<X64PagedObservation> Observations;
  size_t Consumed = 0;
  /// Supported CR4 bits outside X86PagingFeatures, from the original CPU.
  std::optional<uint32_t> OtherCR4Features;
  /// True only for serialized ordinary RAM without external writers or
  /// split/bus-lock traps. The caller owns this memory through commit.
  bool SerializedLockedRAM = false;
  std::optional<unsigned> BaseMSRAddressBits;
  /// Unknown model or hidden CPUID alone does not select among these outcomes.
  std::optional<X64PagedPrefetchW> PrefetchW;
};
} // namespace neverd::analysis
#endif // NEVERD_ANALYSIS_ARCH_X86_64_X64PAGEDENTRYINPUTS_H
