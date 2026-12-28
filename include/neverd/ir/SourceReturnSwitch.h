//===- SourceReturnSwitch.h - Pure sparse result tables ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A tree of comparisons, selects and switches can represent a single
/// mapping from an integer parameter to constants. Ask a source adapter to
/// follow a path using only comparisons with that parameter. Each comparison
/// narrows the interval on which the entire path, not just its answer, is
/// unchanged. Advancing past the interval covers the complete input domain
/// without enumerating it or assuming a body of samples is representative.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_SOURCERETURNSWITCH_H
#define NEVERD_IR_SOURCERETURNSWITCH_H

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/NdOps.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::source_regions {

class SelectorInterval {
  uint64_t First, Last;
  size_t &Work;

public:
  SelectorInterval(uint64_t First, uint64_t Last, size_t &Work)
      : First(First), Last(Last), Work(Work) {}

  bool step() {
    if (!Work)
      return false;
    --Work;
    return true;
  }

  /// Unsigned order relative to a literal in the selector's bit width.
  /// No other observation of the selector is needed or permitted.
  int compare(uint64_t K) {
    if (First > K)
      return 1;
    if (First == K) {
      Last = First;
      return 0;
    }
    Last = std::min(Last, K - 1);
    return -1;
  }

  /// High and Fast both use NdOp. Preserve the literal's operand order.
  std::optional<bool> test(NdOp Op, uint64_t K, bool Flip) {
    int Order = compare(K);
    if (Flip)
      Order = -Order;
    switch (Op) {
    case NdOp::INT_LESS:
      return Order < 0;
    case NdOp::INT_LESSEQUAL:
      return Order <= 0;
    case NdOp::INT_EQUAL:
      return Order == 0;
    case NdOp::INT_NOTEQUAL:
      return Order != 0;
    default:
      return std::nullopt;
    }
  }

  uint64_t last() const { return Last; }
};

template <class Site> struct ConstantResult {
  uint64_t Value;
  const Site *Origin;
};

template <class Site> struct ReturnSwitch {
  std::vector<std::pair<uint64_t, ConstantResult<Site>>> Cases;
  ConstantResult<Site> Default{};
};

/// The adapter must reject effects, unsupported tests, and non-literal
/// results. A non-singleton range that differs from the default is a range
/// test, not a sparse list of case labels. Preserve the original in that case.
template <class Site, class Evaluate>
std::optional<ReturnSwitch<Site>> collectReturnSwitch(unsigned Width,
                                                      Evaluate Path) {
  if (Width == 0 || Width > 64)
    return std::nullopt;
  ReturnSwitch<Site> Out;
  size_t Work = limits::ir::kSourceRegionWork;
  bool HaveDefault = false;
  const uint64_t Max = UINT64_MAX >> (64 - Width);
  for (uint64_t First = 0;;) {
    SelectorInterval Interval(First, Max, Work);
    const auto Result = Path(Interval);
    if (!Result)
      return std::nullopt;
    if (First == Interval.last()) {
      if (Out.Cases.size() == limits::kMaxCompareTreeCases)
        return std::nullopt;
      Out.Cases.emplace_back(First, *Result);
    } else if (!HaveDefault) {
      Out.Default = *Result;
      HaveDefault = true;
    } else if (Result->Value != Out.Default.Value) {
      return std::nullopt;
    } else if (Result->Origin != Out.Default.Origin) {
      Out.Default.Origin = nullptr;
    }
    if (Interval.last() == Max)
      break;
    First = Interval.last() + 1;
  }
  if (!HaveDefault)
    return std::nullopt;
  llvm::erase_if(Out.Cases, [&](const auto &Case) {
    if (Case.second.Value != Out.Default.Value)
      return false;
    if (Case.second.Origin != Out.Default.Origin)
      Out.Default.Origin = nullptr;
    return true;
  });
  if (Out.Cases.size() < limits::kMinCompareTreeTargets)
    return std::nullopt;
  return Out;
}

} // namespace neverd::source_regions

#endif // NEVERD_IR_SOURCERETURNSWITCH_H
