//===- MIPSTimingCheck.h - Code that keeps to a pipeline -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// On a MIPS I to III processor some results reach the instructions behind
/// the one that computes them late: a MIPS I load's register holds the loaded
/// value one instruction later. A compiler fills the gap, and then the code
/// means what it means on any later processor. Whoever reads it that way,
/// without the marks of its timing (Decoder::setMIPSTimingMarks), has to see
/// first that it does so on every way through the function.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_MIPS_MIPSTIMINGCHECK_H
#define NEVERD_IR_LOW_MIPS_MIPSTIMINGCHECK_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd {
struct BinaryImage;
struct LowFunc;
} // namespace neverd

namespace neverd::mips {

/// A call, or a jump that enters another function for good.
struct TimedCall {
  /// How many instructions of its run have run when the callee starts.
  uint32_t Behind = 0;
  /// The callee's address, InvalidVA where it is computed.
  va_t Callee = InvalidVA;
  /// The run may go on without the call: it is made under a condition.
  bool MayNotBeMade = false;
};

/// Code that runs from its first instruction to its last.
struct TimedRun {
  /// Its instructions as they execute: a transfer comes before its delay slot.
  std::vector<va_t> Instructions;
  /// The calls among them, in their order.
  std::vector<TimedCall> Calls;
  /// The runs it goes on in.
  std::vector<uint32_t> Next;
};

/// Whether the processor of \p Image delivers some results late.
bool deliversLate(const BinaryImage &Image);

/// The first instruction found in \p Runs that uses what an instruction before
/// it has not delivered yet, or that the timing of is not known where one has
/// not. The first instructions of a callee at a known address count for the
/// call. Everything is there where the function starts, with the run
/// \p Entry, where no run leads to, and where a call comes back: functions
/// hand values over so by convention.
std::optional<va_t> findTimingHazard(const BinaryImage &Image,
                                     llvm::ArrayRef<TimedRun> Runs,
                                     uint32_t Entry);

/// The same for the graph of \p Func.
std::optional<va_t> findTimingHazard(const BinaryImage &Image,
                                     const LowFunc &Func);

/// Why a function with such an instruction at \p Address is not read.
std::string timingHazardText(va_t Address);

} // namespace neverd::mips

#endif // NEVERD_IR_LOW_MIPS_MIPSTIMINGCHECK_H
