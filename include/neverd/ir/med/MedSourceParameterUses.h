#ifndef NEVERD_IR_MED_MEDSOURCEPARAMETERUSES_H
#define NEVERD_IR_MED_MEDSOURCEPARAMETERUSES_H

#include "neverd/Common.h"
#include "neverd/ir/NdTypes.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd {
struct MedFunc;
struct SourceFunctionTypeHint;

enum class SourceEntryDemand {
  EffectsAndReturns,
  // Positive evidence for inputs reaching effects, including independently
  // proven terminal graphs. This cannot prove that a return-only input is
  // dead, or that any result carrier is fully defined.
  EffectsOnly
};

/// Observable incoming bytes keyed by physical entry register. Bit I denotes
/// byte I of that register, including wide vector carriers. Unknown graphs
/// return no proof; this does not establish types or a rewriting ABI.
std::optional<std::map<uint64_t, uint64_t>> observedMedSourceEntryBytes(
    const MedFunc &Function, const SourceFunctionTypeHint &Hint,
    SourceEntryDemand Demand = SourceEntryDemand::EffectsAndReturns);

/// Entry registers whose bytes can reach observable effects or a declared
/// source return carrier. Unknown/over-budget graphs return no proof. This
/// does not remove operations or establish a machine rewriting ABI.
std::optional<std::set<uint64_t>> observedMedSourceEntryRegisters(
    const MedFunc &Function, const SourceFunctionTypeHint &Hint,
    SourceEntryDemand Demand = SourceEntryDemand::EffectsAndReturns);

/// Identify complete pointer-sized inputs forwarded to source-bound pointer
/// parameters through copies and PHIs, without conflicting scalar uses. A
/// full-width null comparison neither proves nor conflicts with a pointer.
/// A plain byte load through the whole address is compatible only with
/// byte-pointer declarations. The read alone never proves a pointer type.
/// The result follows MedFunc::Params, including false entries for unused
/// slots. This refines source projection candidates only: it neither mutates
/// MedIR types nor establishes address provenance, ownership, or rewrite
/// authority.
std::vector<bool> inferMedSourcePointerParameters(const MedFunc &Function);

/// The same whole-value use proof, including recovered call arguments whose
/// fixed scalar declarations the caller has admitted for this architecture.
/// Entries map callee identity to source parameter order. Missing declarations,
/// incompatible counts and conflicting scalar observations supply no pointer
/// evidence. This does not bind a source ABI or grant address provenance.
std::vector<bool> inferMedSourcePointerParameters(
    const MedFunc &Function, Arch Architecture,
    const std::map<va_t, std::vector<TypeRef>> &CalleeParameters);
/// The same whole-value proof with retained compatible object-pointee types.
/// Null entries have no pointer proof. Conflicting or unsupported pointee
/// identities retain a generic pointer of the target width. These source
/// candidates add neither storage extents nor native ABI authority.
/// CalleeRegisterParameters is separate evidence for calls recovered in the
/// callee's own integer-register order. The caller must prove that the type
/// list follows every slot in that order; source-order declarations alone
/// cannot provide these facts.
std::vector<TypeRef> inferMedSourcePointerParameterTypes(
    const MedFunc &Function, Arch Architecture,
    const std::map<va_t, std::vector<TypeRef>> &CalleeParameters = {},
    const std::map<va_t, std::vector<TypeRef>> &CalleeRegisterParameters = {});

struct MedCallInfo;
struct MedOp;

/// Parameter roles of individual recovered calls, not of all calls to
/// the same variadic import. A reload is an observed whole-word read of
/// its unique private parameter spill. These annotations are valid only
/// for the exact body and call bindings that supplied them.
struct MedSourcePointerEvidence {
  std::map<const MedCallInfo *, std::vector<TypeRef>> CallParameters;
  std::map<const MedOp *, const MedOp *> Reloads;
  /// Exact source-order operands can also arrive without a MedCallInfo.
  std::map<const MedOp *, std::vector<TypeRef>> ExplicitParameters;
};

std::vector<TypeRef> inferMedSourcePointerParameterTypes(
    const MedFunc &Function, Arch Architecture,
    const std::map<va_t, std::vector<TypeRef>> &CalleeParameters,
    const std::map<va_t, std::vector<TypeRef>> &CalleeRegisterParameters,
    const MedSourcePointerEvidence &Sites);
} // namespace neverd
#endif
