//===- JumpTableResolvedEdges.cpp - Facts on resolved table edges ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What reaching a target of a resolved jump says of the index the jump
/// dispatched on.  A compiler that knows a second switch over the same value
/// from the case of the first enters it behind its range check.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/CFGBuilder.h"

#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

std::optional<std::vector<CFGBuilder::JumpTableEdgeFact>>
CFGBuilder::resolvedTableEdges(va_t Except, size_t &Budget) const {
  const auto Consume = [&](size_t Count, size_t Factor) {
    if (Count > Budget / Factor) {
      Budget = 0;
      return false;
    }
    Budget -= Count * Factor;
    return true;
  };
  // The value whose number selects the entry: the only index of the only load
  // that reads the table in steps of its entries.
  const auto EntryIndex =
      [](const JumpTableInfo &Info) -> const JumpTableValueOccurrence * {
    if (!Info.IndexDomainAuthenticated || Info.MutatedUnsafe ||
        Info.TwoTableSelect || Info.UseSharedDispatchSelector ||
        !Info.IndexValueAlternatives.empty() || !Info.HasBaseAddr ||
        Info.LoadRoles.size() != (Info.TwoLevelIndex ? 2u : 1u) ||
        Info.TwoLevelIndex != Info.TwoLevelIndexRange.has_value())
      return nullptr;
    const JumpTableLoadRole &Role = Info.LoadRoles.front();
    const va_t Base =
        Info.TwoLevelIndex ? Info.TwoLevelIndexRange->BaseAddr : Info.BaseAddr;
    const uint64_t Step = Info.TwoLevelIndex
                              ? Info.TwoLevelIndexRange->EntryStride
                          : Info.EntryStride ? Info.EntryStride
                                             : Info.EntrySize;
    if (Role.AllowedBases.size() != 1 || Role.AllowedBases.front() != Base ||
        Step == 0 || Role.AddressScale != Step || Role.IsLiteralCoordinate ||
        Role.HasBaseSelect || Role.HasBaseMaskBlend ||
        Role.FrameStorage != JumpTableFrameStorageRole{} ||
        Role.Indices.size() != 1 || Role.Indices.front().DefinedAtPoint ||
        Role.Indices.front().Value.isConst())
      return nullptr;
    return &Role.Indices.front();
  };

  std::vector<JumpTableEdgeFact> Facts;
  for (const auto &[Branch, Info] : ResolvedTableInfo) {
    constexpr size_t RecordWork = 16;
    if (!Consume(llvm::Log2_64_Ceil(Insns.size() + 1) + 1, 1) ||
        !Consume(1, RecordWork))
      return std::nullopt;
    const auto Jump = Insns.find(Branch);
    const JumpTableValueOccurrence *Index = EntryIndex(Info);
    if (Branch == Except || Jump == Insns.end() || !Index)
      continue;
    const std::vector<va_t> &Targets = Jump->second.JumpTableTargets;
    const std::vector<uint32_t> &Numbers = !Info.RuntimeSlotIndices.empty()
                                               ? Info.RuntimeSlotIndices
                                               : Info.EntryIndices;
    if (Targets.empty() || Targets.size() > limits::kMaxJumpTableEntries ||
        Targets.size() != (Numbers.empty() ? Info.TwoLevelIndex
                                                 ? Info.ExplicitTargets.size()
                                                 : Info.MaxEntries
                                           : Numbers.size()))
      continue;
    if (!Consume(Targets.size(), 2 * (llvm::Log2_64_Ceil(Targets.size()) + 1)))
      return std::nullopt;
    JumpTableEdgeFact &Fact = Facts.emplace_back();
    Fact.Branch = Branch;
    Fact.Index = *Index;
    Fact.Entries.reserve(Targets.size());
    for (size_t I = 0; I < Targets.size(); ++I)
      Fact.Entries.emplace_back(Targets[I], Numbers.empty() ? I : Numbers[I]);
    std::sort(Fact.Entries.begin(), Fact.Entries.end());
  }
  return Facts;
}

} // namespace neverd
