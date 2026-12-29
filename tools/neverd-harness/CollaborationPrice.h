//===- CollaborationPrice.h - Local agent price and reservation -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep the confirmation and runtime debit in the same integer units.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_COLLABORATIONPRICE_H
#define NEVERD_TOOLS_HARNESS_COLLABORATIONPRICE_H

#include "Config.h"

#include <QRegularExpression>
#include <QVariantMap>

namespace neverd::harness {
struct CollaborationPrice {
  qint64 BudgetMicros;
  qint64 RateMillis;

  static CollaborationPrice from(const QVariantMap &request) {
    // Do not round a missing price or an extra decimal place down to zero.
    const auto units = [](const QString &text, int decimals) -> qint64 {
      static const QRegularExpression decimal(
          R"(\A([0-9]{1,6})(?:\.([0-9]+))?\z)");
      const auto match = decimal.match(text);
      if (!match.hasMatch() || match.capturedLength(2) > decimals)
        return 0;
      return (match.captured(1) +
              match.captured(2).leftJustified(decimals, '0'))
          .toLongLong();
    };
    return {units(request.value("budgetUsd").toString(), 6),
            units(request.value("rateUsd").toString(), 3)};
  }

  bool valid() const {
    return BudgetMicros > 0 && BudgetMicros <= kCollabMaxBudgetMicros &&
           RateMillis > 0 && RateMillis <= kCollabMaxRateMillis;
  }

  static qint64 charge(qint64 tokens, qint64 rateMillis) {
    // Mills per million tokens, rounded up to microdollars per request.
    return (tokens * rateMillis + 999) / 1000;
  }
};
} // namespace neverd::harness
#endif
