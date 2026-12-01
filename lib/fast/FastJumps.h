//===- FastJumps.h - Computed jumps of the fast route ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Says what each computed jump of an evaluated function is: a jump table
/// whose index a guard on the only path to it bounds, a jump to another
/// function made with the frame given back, or neither. Nothing is assumed
/// from bytes that merely look like code: a table's entries are read from
/// memory that is read-only once loaded, as many as the guard allows.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTJUMPS_H
#define NEVERD_LIB_FAST_FASTJUMPS_H

#include "FastEvaluate.h"
#include "FastGraph.h"
#include "FastPrint.h"
#include "FastRegisters.h"
#include "FastValue.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace fast {

struct ResolvedJump {
  /// The computed jump, as an index into FunctionBody::Statements.
  uint32_t Statement = NoStatement;
  JumpKind Kind = JumpKind::Unresolved;
  /// Table: the value that selects the case, and where each case starts,
  /// by that value.
  Value Index = NoValue;
  std::vector<va_t> Targets;
  /// Unresolved: why.
  std::string Why;
};

/// How a jump table's destination is formed from its index, as an
/// architecture's matcher reads it from the destination's value.
struct JumpTableShape {
  /// The value scaled into the table.
  Value Index = NoValue;
  /// Where the table starts and how wide an entry is.
  uint64_t Table = 0;
  unsigned EntryBytes = 0;
  enum class Entry : uint8_t {
    /// A signed offset from Base.
    SignedOffset,
    /// An unsigned offset from Base.
    UnsignedOffset,
    /// The destination itself.
    Address,
  } Entries = Entry::SignedOffset;
  uint64_t Base = 0;
};

/// The x86 shapes: false when \p Destination is none of them.
bool matchX86JumpTable(const ValueGraph &Values, Value Destination,
                       JumpTableShape &Shape);

/// Classifies the computed jumps of \p Body, the function at
/// \p FunctionEntry, into \p Jumps, one entry for each. May add values to
/// \p Values.
void resolveComputedJumps(const BinaryImage &Image,
                          const RegisterModel &Registers,
                          const ImageNames &Names, const FunctionGraph &Graph,
                          const FunctionBody &Body, ValueGraph &Values,
                          va_t FunctionEntry, std::vector<ResolvedJump> &Jumps);

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTJUMPS_H
