//===- FastJumps.h - Computed jumps of the fast route ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Classifies computed transfers as fixed or indexed successors, tail
/// calls, runtime transfers with explicit destinations, or refusals.
/// Entries of memory tables must be immutable once loaded.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTJUMPS_H
#define NEVERD_LIB_FAST_FASTJUMPS_H

#include "FastEvaluate.h"
#include "FastGraph.h"
#include "FastPrint.h"
#include "FastRegisters.h"
#include "FastSummary.h"
#include "FastValue.h"

#include "llvm/ADT/SmallVector.h"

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
  /// A fixed successor has no index. A runtime transfer with cases keeps
  /// the original destination for all other values of the index.
  Value Index = NoValue;
  std::vector<JumpCase> Targets;
  /// Unresolved: why, and whether it is that the destination has none of
  /// the forms a jump table has while the frame is still in place.
  std::string Why;
  bool Unmatched = false;
  /// A dynamic target whose expression is available even if no successor
  /// is proven. Invalid entries and resource limits do not qualify.
  bool OpenTarget = false;
  /// Keep the evidence for a runtime source in the listing.
  bool Describe = false;
  /// The cases are places in a run of code (JumpTableShape::Entry::Place).
  bool IntoCode = false;
  /// The destination is read from a register a call was taken to leave
  /// anything in.
  bool LeftByCall = false;
  /// What a function it calls returns was asked for, to bound its index.
  bool AsksResults = false;
  /// Its table was read to where the image shows it to end, not to a bound
  /// the code gives the index.
  bool OpenTable = false;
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
    /// Nothing is read: the destination is the place of the entry, in a run
    /// of code that often holds a jump for each case.
    Place,
    /// Add a word to Base at the entry width, then sign extend the sum.
    SignedWordOffset,
  } Entries = Entry::SignedOffset;
  uint64_t Base = 0;
  /// An offset counts units of two to the power Shift.
  unsigned Shift = 0;
};

/// Reads \p Destination, a value of \p AddressBytes, as a jump through a
/// table of any form: an entry as wide as an address that is the
/// destination, read at table + index * its width; or an entry read so,
/// of one, two or four bytes widened with zeros or with its sign or as
/// wide as an address, shifted left by a constant and added to a constant
/// base. False for anything else. An architecture's matcher takes from
/// these the forms its compilers write.
bool matchGeneralJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                           Value Destination, JumpTableShape &Shape);

/// A relocated PE32 jump names the table, without proving its targets.
bool hasRelocatedX86TableBase(const BinaryImage &Image,
                              const ExploredInstruction &Insn,
                              const JumpTableShape &Shape);

/// The shapes of each architecture: false when \p Destination is none of
/// them.
bool matchX86JumpTable(const ValueGraph &Values, unsigned AddressBytes,
                       Value Destination, JumpTableShape &Shape);
bool matchAArch64JumpTable(const ValueGraph &Values, unsigned AddressBytes,
                           Value Destination, JumpTableShape &Shape);
bool matchARMJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                       Value Destination, JumpTableShape &Shape);
bool matchMIPSJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                        Value Destination, JumpTableShape &Shape);
bool matchPowerPCJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                           Value Destination, JumpTableShape &Shape);
bool matchRISCVJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                         Value Destination, JumpTableShape &Shape);

/// What the values \p V may be where it is read, carried through the
/// registers the blocks before leave: Constants, and the integer results
/// of calls of the function to a known destination, by statement in
/// Calls. False where it may be anything else, as what a register held
/// where the function started. \p Narrowest is the fewest low bytes of
/// those values kept on the way, and \p NarrowestSigned the fewest widened
/// with their sign: a value as large as their weight, or as half of it, is
/// not the value read. May add values to \p Values.
bool sourcesOf(const RegisterModel &Registers, const FunctionGraph &Graph,
               const FunctionBody &Body, ValueGraph &Values, Value V,
               llvm::SmallVectorImpl<uint64_t> &Constants,
               llvm::SmallVectorImpl<uint32_t> &Calls, unsigned &Narrowest,
               unsigned &NarrowestSigned);
/// Whether \p Largest, the largest of the values sourcesOf found, passes
/// through what it found them to pass through unchanged.
bool sourcesFit(uint64_t Largest, unsigned Narrowest, unsigned NarrowestSigned);
/// Classifies the computed jumps of \p Body, evaluated from
/// \p Function, into \p Jumps, one entry for each. \p Facts, where
/// given, says what the functions it calls return. A table whose index
/// nothing checks is read where \p ReadsOpenTables is set, and otherwise
/// leaves where its jump goes unknown. May add values to \p Values.
void resolveComputedJumps(const BinaryImage &Image,
                          const RegisterModel &Registers,
                          const ImageNames &Names, const FunctionGraph &Graph,
                          const FunctionBody &Body, ValueGraph &Values,
                          const ExploredFunction &Function,
                          std::vector<ResolvedJump> &Jumps,
                          const CallFacts *Facts = nullptr,
                          bool ReadsOpenTables = true);

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTJUMPS_H
