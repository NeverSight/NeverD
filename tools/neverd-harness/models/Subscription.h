//===- Subscription.h - Subscription identifiers ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Stable identifiers for the local profile, credential namespace and UI.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_MODELS_SUBSCRIPTION_H
#define NEVERD_TOOLS_HARNESS_MODELS_SUBSCRIPTION_H

#include <QString>

namespace neverd::harness {
enum class Subscription { None, Grok, OpenCodeGo };

inline QString subscriptionId(Subscription provider) {
  switch (provider) {
  case Subscription::Grok:
    return "grok";
  case Subscription::OpenCodeGo:
    return "opencode-go";
  case Subscription::None:
    return {};
  }
  Q_UNREACHABLE();
}

inline Subscription subscriptionFor(const QString &id) {
  for (auto provider : {Subscription::Grok, Subscription::OpenCodeGo})
    if (id == subscriptionId(provider))
      return provider;
  return Subscription::None;
}

inline QString subscriptionName(Subscription provider) {
  switch (provider) {
  case Subscription::Grok:
    return "Grok";
  case Subscription::OpenCodeGo:
    return "OpenCode Go";
  case Subscription::None:
    return {};
  }
  Q_UNREACHABLE();
}
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_MODELS_SUBSCRIPTION_H
