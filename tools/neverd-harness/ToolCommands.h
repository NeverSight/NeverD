//===- ToolCommands.h - Harness tool management commands --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Manage the user tool catalog without starting a provider or a model.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_TOOLCOMMANDS_H
#define NEVERD_TOOLS_HARNESS_TOOLCOMMANDS_H

#include <QString>
#include <QStringList>
#include <QVariantMap>

namespace neverd::harness {
inline constexpr auto kGatewayServerName = "neverd";

/// Return an error or a refreshed provider list without command arguments.
QVariantMap toolCommand(const QString &home, const QStringList &arguments);
/// Register the workspace gateway for one supported client without changing
/// grants, approvals or an existing server. Never return client file contents.
QVariantMap registerGatewayClient(const QString &client, const QString &command,
                                  const QStringList &arguments);
int runToolCommand(const QString &home, const QStringList &arguments);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_TOOLCOMMANDS_H
