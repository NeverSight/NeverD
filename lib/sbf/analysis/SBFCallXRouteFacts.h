//===- SBFCallXRouteFacts.h - Selected route conditions ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Private extension of the ordinary CALLX route checker. Discovery cannot
/// enter a callback by assumption, supply a register, or inject a memory
/// word. Every candidate is replayed from an unknown machine.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SBF_ANALYSIS_SBFCALLXROUTEFACTS_H
#define NEVERD_LIB_SBF_ANALYSIS_SBFCALLXROUTEFACTS_H

#include "neverd/sbf/analysis/SBFDataflow.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

namespace neverd::sbf {
struct CallXProof;
namespace callx {

class Graph;

/// Extent of the route's first automatic frame, or zero when its
/// spills may alias the checked input.
size_t privateFrameSize(const Graph &G);

class RouteFacts {
public:
  RouteFacts(const Graph &G, CallXProof &Proof);
  const MedInstruction *instruction(size_t Slot) const;
  bool permitsCall(const MedInstruction &I, const MachineState &S,
                   bool Returns) const;
  bool preserve(const MedInstruction &I, MachineState &S,
                llvm::ArrayRef<unsigned> Tail);
  void transfer(const MedInstruction &I, MachineState &S);
  void boundary() {
    Bits = {};
    Bump = {};
  }
  struct Skipped {
    size_t Step;
    size_t Entry;
    RegisterState Args;
  };
  llvm::SmallVector<Skipped, 1> Calls;
  void skip(size_t Step, const MedInstruction &I, std::optional<size_t> Target,
            const MachineState &S);
  std::optional<bool> branch(const MedInstruction &I, const MachineState &S);
  struct Tagged {
    size_t Load;
    RegisterValue Pointer;
    RegisterValue Table;
  };
  std::optional<Tagged> Payload;
  std::optional<size_t> Conflict;
  /// A prior independent choice restricting a conflicting value.
  std::optional<size_t> Reconsider;
  /// A repeated range check with an alternative to a conflicting equality.
  std::optional<size_t> Bypass;
  llvm::SmallVector<size_t, 16> Choices;
  /// An optional, separate replay can establish that a tested caller
  /// argument really was read back from the same private stack word.
  struct JoinedGuard {
    size_t GuardStep, ReadStep;
    unsigned Register;
    std::optional<RegisterValue> Word;
    bool Reloaded = false;
    std::optional<size_t> OpaqueStep;
  };
  std::optional<JoinedGuard> Guard;
  const Graph &G;
  CallXProof &Proof;

private:
  bool store(const MedInstruction &I, MachineState &S);
  std::shared_ptr<SymbolicAddressSpace> Heap;
  enum class Cursor { Unknown, Base, End };
  std::array<Cursor, kRegisterCount> Bump{};
  bool InlineAllocation = false;
  std::optional<size_t> FirstStore;

  // A zero-filled fragment of a displaced immutable value.
  struct Fragment {
    RegisterValue Source;
    uint64_t Mask;
    int Shift;
  };
  std::array<std::optional<Fragment>, kRegisterCount> Bits{};
};

llvm::Expected<std::optional<size_t>>
verifyRoute(const SBFProgram &P, llvm::ArrayRef<unsigned> Route,
            MachineState &State, RouteFacts &Facts);

} // namespace callx
} // namespace neverd::sbf

#endif // NEVERD_LIB_SBF_ANALYSIS_SBFCALLXROUTEFACTS_H
