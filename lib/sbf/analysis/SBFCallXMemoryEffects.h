//===- SBFCallXMemoryEffects.h - CALLX writes ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Private mod/ref summaries. Symbolic StackAddress bases 1..11 denote entry
/// registers, with base 11 denoting the entry frame. They are never VM values
/// or addresses; shared transfers bind their scalar values and access
/// footprints.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SBF_ANALYSIS_SBFCALLXMEMORYEFFECTS_H
#define NEVERD_LIB_SBF_ANALYSIS_SBFCALLXMEMORYEFFECTS_H

#include "neverd/sbf/analysis/SBFDataflow.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace neverd::sbf::callx_detail {

/// Restore facts shared by every selected tag case. A literal needed by a
/// guarded load is also a valid origin if the scalar table cannot retain it.
void restoreTaggedValues(
    const StoredRegisterMemory &Selected,
    llvm::ArrayRef<std::pair<RegisterValue, unsigned>> GuardedLoads,
    StoredRegisterMemory &Values, StoredRegisterMemory &Origins,
    std::optional<std::pair<RegisterValue, unsigned>> ForwardedLoad);

RegisterState symbolicInputs();
RegisterValue substituteOrigin(const RegisterValue &Origin,
                               const RegisterState &Entry,
                               const SBFProgram &Program);
ProvenValueSet
substituteOrigins(const ProvenValueSet &Origins,
                  const std::array<ProvenValueSet, kRegisterCount> &Entry,
                  const SBFProgram &Program);

/// Tests every possible destination against a half-open virtual address
/// window, accounting for unknown frame depth and arithmetic overflow.
bool mayWriteWindow(const ProvenValueSet &Bases, int64_t Offset, uint64_t Size,
                    const StoredRegisterMemory &Facts, uint64_t WindowStart,
                    uint64_t WindowEnd);

/// Whether any actual destination alternative can write the input VM region.
/// Unknown, wrapped and formal addresses conservatively may overlap it.
bool mayWriteInputRegion(const ProvenValueSet &Bases, int64_t Offset,
                         uint64_t Size, const StoredRegisterMemory &Facts);

/// The validated ABIv1 count occupies the first eight input bytes. Other
/// input writes may change account contents without changing this word.
bool mayWriteInputCountWord(const ProvenValueSet &Bases, int64_t Offset,
                            uint64_t Size, const StoredRegisterMemory &Facts);

/// Whether a write can touch any heap byte. The checked allocator walk keeps
/// its relational cursor only across stores proved outside this region or
/// stores separately classified against its array and box footprints.
bool mayWriteHeapRegion(const ProvenValueSet &Bases, int64_t Offset,
                        uint64_t Size, const StoredRegisterMemory &Facts);

/// The completed parser relation protects the initialized 48-byte records,
/// including every possible array base and count. Writes below the array may
/// change box contents without changing the record fields. Unknown bounds,
/// wrapping addresses and possible overlap conservatively return true.
bool mayWriteCompletedAccountArray(const ProvenValueSet &Bases, int64_t Offset,
                                   uint64_t Size,
                                   const ProvenValueSet &ArrayBases,
                                   const ProvenValueSet &Counts,
                                   const StoredRegisterMemory &Facts);

/// Store actual typed values after entry-input substitution. This is shared by
/// affine and loaded-field postconditions; private origins never reach it.
size_t applyStoredWord(ScratchState &Scratch, const RegisterValue &Address,
                       const ProvenValueSet &Values, const SBFProgram &Program);

struct MemoryWrite {
  RegisterValue Address;
  uint64_t Size;
  bool operator==(const MemoryWrite &) const = default;
};

struct MemoryEffects {
  bool Unknown = false;
  bool WritesFrames = false;
  // Coalesced intervals: at most one per entry register and one absolute
  // interval per VM region. A cross-region or out-of-range absolute write
  // collapses all absolute intervals. Filled holes are only may-writes.
  std::vector<MemoryWrite> Writes;

  bool operator==(const MemoryEffects &Other) const {
    if (Unknown || Other.Unknown)
      return Unknown == Other.Unknown;
    return WritesFrames == Other.WritesFrames && Writes == Other.Writes;
  }

  void addWrite(RegisterValue Address, uint64_t Size, const SBFProgram &Program,
                const SymbolicAddressSpace *Addresses = nullptr);
  void include(const MemoryEffects &Callee, const RegisterState &Entry,
               const SBFProgram &Program,
               const SymbolicAddressSpace *Addresses = nullptr);
  bool invalidatesEntryFrame(const RegisterValue &Address, uint64_t Size,
                             const SBFProgram &Program) const;
  bool invalidate(ScratchState &Scratch,
                  const std::array<ProvenValueSet, kRegisterCount> &Entry,
                  const SBFProgram &Program) const;
};

/// Exact-width postconditions at absolute scratch addresses or relative to a
/// function's entry registers. Symbolic keys are bases and signed
/// displacements, never synthetic VM addresses. Distinct entry registers may
/// alias; a write through either invalidates the other's cells. CFG joins meet
/// cell presence and join complete stored alternatives under the value limit.
class MemoryPostconditions {
public:
  void clear() {
    Values.clear();
    Copies.clear();
  }
  void transformSymbols(llvm::function_ref<RegisterValue(RegisterValue)> Map);
  void store(const RegisterValue &Address, uint64_t Size,
             const ProvenValueSet &Value, const SBFProgram *Program = nullptr,
             const SymbolicAddressSpace *Addresses = nullptr);
  ProvenValueSet read(const RegisterValue &Address,
                      uint64_t ByteWidth = sizeof(uint64_t)) const;
  void storeExpression(const RegisterValue &Address, size_t Expression,
                       const SBFProgram *Program = nullptr,
                       const SymbolicAddressSpace *Addresses = nullptr);
  std::optional<size_t> readExpression(const RegisterValue &Address) const;
  void discardExpressions();
  size_t expressionCount() const;
  void visitValues(
      llvm::function_ref<void(const RegisterValue &, const ProvenValueSet &,
                              std::optional<size_t>)>
          Visit) const;
  void
  visitScalarValues(llvm::function_ref<void(const RegisterValue &, unsigned,
                                            const ProvenValueSet &)>
                        Visit) const;
  void copyFrom(const RegisterValue &Source, const RegisterValue &Destination,
                uint64_t Size, const SBFProgram &Program);
  void recordInputCopy(const RegisterValue &Source,
                       const RegisterValue &Destination, uint64_t Size,
                       const MemoryEffects &Before);
  void discardInputCopies() { Copies.clear(); }
  size_t copyCount() const { return Copies.size(); }
  using ExpressionJoin = llvm::function_ref<std::optional<size_t>(
      const ProvenValueSet &, std::optional<size_t>, const ProvenValueSet &,
      std::optional<size_t>)>;
  void meet(const MemoryPostconditions &Other,
            ExpressionJoin MergeExpression = nullptr);
  void invalidate(const MemoryEffects &Effects, const RegisterState &Entry,
                  const SBFProgram &Program);
  void include(const MemoryPostconditions &Callee,
               const std::array<ProvenValueSet, kRegisterCount> &Entry,
               const SBFProgram &Program, const MemoryEffects *Before = nullptr,
               const SymbolicAddressSpace *Addresses = nullptr);
  size_t apply(ScratchState &Scratch,
               const std::array<ProvenValueSet, kRegisterCount> &Entry,
               const SBFProgram &Program,
               const ScratchState *EntryScratch = nullptr) const;
  size_t size() const { return Values.size(); }
  size_t wordCount() const;
  uint64_t retainedByteEstimate() const;
  bool operator==(const MemoryPostconditions &) const = default;

private:
  struct InputCopy {
    RegisterValue Source;
    RegisterValue Destination;
    uint64_t Size;
    MemoryEffects Before;
    bool operator==(const InputCopy &) const = default;
  };
  llvm::SmallVector<InputCopy, 0> Copies;
  void invalidate(const RegisterValue &Address, uint64_t Size,
                  const SBFProgram *Program = nullptr,
                  const SymbolicAddressSpace *Addresses = nullptr);
  // Expression IDs describe captured entry-input values, never VM bits. They
  // share address invalidation with affine origins and meet only identical IDs.
  using StoredValue = std::variant<ProvenValueSet, size_t>;
  std::map<std::tuple<RegisterValue::Kind, uint64_t, int64_t, uint64_t>,
           StoredValue>
      Values;
};

} // namespace neverd::sbf::callx_detail

#endif // NEVERD_LIB_SBF_ANALYSIS_SBFCALLXMEMORYEFFECTS_H
