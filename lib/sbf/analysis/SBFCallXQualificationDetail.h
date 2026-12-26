//===- SBFCallXQualificationDetail.h - Proof graph --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The raw predecessor relation and guest-entry boundaries shared by
/// conditional CALLX analyses. No inferred function partition is required.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SBF_ANALYSIS_SBFCALLXQUALIFICATIONDETAIL_H
#define NEVERD_LIB_SBF_ANALYSIS_SBFCALLXQUALIFICATIONDETAIL_H

#include "SBFCallXOrigins.h"

#include "neverd/sbf/SBFIR.h"
#include "neverd/sbf/analysis/SBFCallXQualification.h"
#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/runtime/SBFVMConfig.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd::sbf::callx {

using Value = RegisterValue;
using Kind = Value::Kind;
using Slots = llvm::SmallVector<size_t, 2>;

inline Value operand(const MedInstruction &I, const RegisterState &R) {
  if (I.Semantics.Source == OperandSourceKind::SourceRegister)
    return R[I.Src];
  return {Kind::Constant,
          normalizeImmediate(I.Immediate, I.Semantics.Immediate)};
}

inline size_t after(const MedInstruction &I) { return I.Slot + I.SlotWidth; }

std::optional<bool> decide(const MedInstruction &I, const MachineState &M);

struct Adapter {
  size_t Entry;
  size_t Call;
};

class Graph {
public:
  Graph(const SBFProgram &Program, const CallXRelocatedClosure &Closure,
        const Origins &Sources, const CallXQualificationOptions &Options,
        CallXQualification &Report);

  const SBFProgram &P;
  const CallXRelocatedClosure &Closure;
  const Origins &Sources;
  const CallXQualificationOptions &Options;
  CallXQualification &Report;
  MedInstructionIndex Index;
  llvm::BitVector Reachable;
  llvm::BitVector External;
  /// Completed exclusions, indexed before route discovery and refreshed
  /// after the later guard and projection passes. Never narrow the
  /// underlying graph used for all-predecessor proofs.
  llvm::BitVector Excluded;
  /// Same-activation successors on shortest paths to an EXIT. Include
  /// indirect-only entries; the closure's panic sinks are direct callees.
  std::vector<size_t> ExitNext;
  llvm::DenseMap<size_t, size_t> BorrowedMethods;
  std::set<uint64_t> Materialized;
  std::vector<llvm::SmallVector<size_t, 1>> Pred;
  llvm::DenseMap<size_t, Slots> Calls;
  /// Candidate indirect caller links, not incoming edges for an exclusion.
  /// Only full route replay can turn one of them into a proved transition.
  llvm::DenseMap<size_t, Slots> Callbacks;
  llvm::DenseSet<size_t> WriterCallbacks;
  std::map<size_t, std::map<int16_t, size_t>> WriterUses;
  struct Dispatch {
    size_t Argument;
    size_t Writer;
    size_t Entry;
    size_t Call;
  };
  llvm::DenseMap<size_t, llvm::SmallVector<Dispatch, 1>> Dispatches;

  llvm::ArrayRef<size_t> callers(size_t S) const {
    const auto It = Calls.find(S);
    if (It == Calls.end())
      return {};
    return It->second;
  }

  void indexExclusions();
  void indexReturns();
  bool canReturn(size_t S) const {
    return S < ExitNext.size() && ExitNext[S] != ExitNext.size();
  }
  bool entry(size_t S) const { return External[S] || Calls.contains(S); }
  bool stops(const MedInstruction &I) const;
  bool guest(const MedInstruction &I) const;
  /// A selected call may assume a normal return from an unknown callee,
  /// never from a known fault or a proved non-returning function.
  bool permitsCall(const MedInstruction &I, const MachineState &M,
                   bool Returns) const;
  std::optional<size_t> target(Value Address) const;
  MachineState initial() const;
  /// A candidate supertrait following a shared method. Callers also
  /// require the destination to be a recognized vtable.
  std::optional<uint64_t> supertrait(uint64_t Base, uint64_t Link) const;

  /// The single-predecessor prefix executed immediately before Slot, in
  /// execution order. Never cross another entry or a repeated instruction.
  Slots prefix(size_t Slot, size_t Limit) const;

  /// All instructions from which the same invocation could reach Slot.
  /// A failed bounded traversal never authorizes an exclusion.
  bool cone(size_t Slot, llvm::DenseSet<size_t> &Live, Slots &Entries,
            size_t Limit) const;

  bool charge(size_t N = 1) const;
  void reclose(const CallXProof &Hole);
};

enum class Detour { Shortest, AvoidOverflow, Forward };

/// Change one conditional edge and rejoin the same invocation. A detour
/// is only a proposal: always replay the complete route before accepting.
bool detour(const Graph &G, llvm::SmallVectorImpl<unsigned> &Route, size_t Bad,
            std::optional<size_t> JoinBefore, std::optional<size_t> Avoid,
            Detour Strategy);

bool methodAdapter(const Graph &G, size_t PC, Adapter &A, bool Forwarded);
bool borrowedArgument(const Graph &G, size_t Materialization, Adapter &A,
                      bool Narrow);
void proveReserveGuards(Graph &G);
void proveResultGuards(Graph &G);
void proveScalarGuards(Graph &G);
void proveTaggedGuards(Graph &G);
void proveCapacityGuards(Graph &G);
void proveCollections(Graph &G);
bool aggregateCommit(const Graph &G, const MedInstruction &I,
                     const MachineState &M);
void proveNullDropGuards(Graph &G);
void proveGuardedSlices(Graph &G);
void proveFormatterBindings(Graph &G);
void proveFormattingReceivers(Graph &G);
void discoverRoutes(Graph &G);
void provePayloadBindings(Graph &G);
void proveProjectedDispatch(Graph &G);

} // namespace neverd::sbf::callx

#endif // NEVERD_LIB_SBF_ANALYSIS_SBFCALLXQUALIFICATIONDETAIL_H
