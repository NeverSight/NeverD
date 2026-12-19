//===- Advisor.h - One independent consultation ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Prepare the same isolated, tool-free request for manual and automatic use.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_ADVISOR_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_ADVISOR_H

#include "models/ProviderCodec.h"

namespace neverd::harness {
struct AdvisorRequest {
  ModelProfile Profile;
  QString Instructions;
  QJsonArray Input;
  qint64 Estimate = 0;

  bool prepare(ModelProfile profile, const QString &model,
               const QString &question, QString &error);
};
QString advisorError(const ModelTurn &turn);
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_ADVISOR_H
