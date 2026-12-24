//===- SeriesSupervisor.h - Live CLI series owner ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The CLI supervisor keeps the outstanding local check alive across loss
/// of its model/scheduler process. Neither side has a replay log of commands.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_PLATFORM_SERIESSUPERVISOR_H
#define NEVERD_TOOLS_HARNESS_PLATFORM_SERIESSUPERVISOR_H

#include "runtime/ExpertBatch.h"

#include <QStringList>

namespace neverd::harness {
class SeriesPipe final : public SeriesChannel {
public:
  QJsonObject exchange(const QJsonObject &request) override;
};
int superviseSeries(const QStringList &arguments, const QString &directory,
                    const QString &manifest, int limit);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_PLATFORM_SERIESSUPERVISOR_H
