//===- CountCertificate.h - Exact bounded count checks ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Independent evidence from a complete user-supplied integer count query.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_COUNTCERTIFICATE_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_COUNTCERTIFICATE_H

#include <QStringView>
#include <optional>

namespace neverd::harness {
struct CountCertificate {
  int Population;
  int Solutions;
};

/// No model output, programs or answer keys participate in this computation.
/// An unsupported or over-budget request is not a count of zero.
std::optional<CountCertificate> certifyCount(QStringView prompt);
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_COUNTCERTIFICATE_H
