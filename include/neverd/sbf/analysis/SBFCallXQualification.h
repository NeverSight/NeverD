//===- SBFCallXQualification.h - Conditional CALLX proofs -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Find conditional dispatch proofs from a loaded program, without a trace,
/// selected instruction path, or externally supplied target set. This is an
/// opt-in query for compiled Rust, not a source of unconditional CFG edges.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_ANALYSIS_SBFCALLXQUALIFICATION_H
#define NEVERD_SBF_ANALYSIS_SBFCALLXQUALIFICATION_H

#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::sbf {

struct SBFProgram;

enum class CallXProofKind : uint8_t {
  Unresolved,
  RelocatedClosure,
  EntryClosure,
  BorrowedDispatch,
  ProjectedDispatch,
  ReserveGuard,
  ResultGuard,
  ScalarGuard,
  TaggedGuard,
  NullDropGuard,
  FieldGuard,
  LocalGuard,
  VectorGuard,
  CapacityGuard,
  BoxGuard,
  PartsGuard,
  FormatterBinding,
  FormattingReceiver,
  PayloadBinding,
  SelectedRoute,
};

/// One decision per raw CALLX. TargetSlot is a conditional guest entry, never
/// the first member of an upper bound. An exclusion has no target. Sites
/// with incomplete proofs stay Unresolved.
struct CallXProof {
  size_t Slot = 0;
  CallXProofKind Kind = CallXProofKind::Unresolved;
  std::optional<size_t> TargetSlot;
  /// Proof cut points, such as the calls into a guarded helper. For a
  /// selected route, the actual sequence of instruction slots instead.
  std::vector<size_t> Witness;
  /// Direct calls used for entry facts or helper expansion.
  std::vector<size_t> InputCalls;
  /// Effects over which a live fact was conditionally retained.
  std::vector<size_t> PrivateEffects;
  std::vector<size_t> Allocations;
  std::vector<size_t> CapacityLoads;
};

/// These are additional premises allowed for this query, not input facts
/// about a particular register, call or address. Disabling one still
/// permits a different derivation that does not use that premise.
struct CallXQualificationOptions {
  /// Non-returning formatters borrow the supplied records through their
  /// adapters. Positive bindings are local to a selected record and writer.
  bool BorrowedFormatting = true;
  /// Method pointers confined to table fields are dispatched by a
  /// same-activation load from their defining base at the field offset,
  /// before the start of any other independently referenced row.
  bool ProjectedMethods = true;
  /// Bind a materialized trait receiver to an independently validated
  /// formatter layout. This never adds an incoming edge.
  bool FormattingReceivers = true;
  /// Insert-only table: growth remaining plus items covers capacity.
  bool ValidTableHeaders = true;
  /// Opaque effects leave the identified private cells intact. Private
  /// frame cells do not overlap a checked input field.
  bool PrivateFrames = true;
  /// Successful bump commits create disjoint, aligned objects.
  bool FreshAllocations = true;
  /// A tagged object's immutable payload can be borrowed by a decoder
  /// of the same representation. Separate from a continuous route.
  bool BorrowedPayloads = true;
  /// A valid byte vector has capacity strictly below the sign bit.
  bool ValidByteVectors = true;
};

struct CallXQualification {
  CallXQualificationOptions Options;
  std::vector<CallXProof> Sites;
  /// Materialization -> method for the borrowed-argument closure.
  std::vector<std::pair<size_t, size_t>> BorrowedMethods;
  size_t InstructionVisits = 0;
  /// Count abandoned guard attempts, not unresolved sites. Another
  /// completed proof can still decide the same site.
  size_t IncompleteSlices = 0;
  bool VisitBudgetExhausted = false;
};

llvm::Expected<CallXQualification>
qualifyCallX(const SBFProgram &Program,
             const CallXQualificationOptions &Options = {});

llvm::json::Object callXQualificationJSON(const CallXQualification &Report);

} // namespace neverd::sbf

#endif // NEVERD_SBF_ANALYSIS_SBFCALLXQUALIFICATION_H
