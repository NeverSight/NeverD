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

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVariantMap>

namespace neverd::harness {
inline constexpr auto kGatewayServerName = "neverd";
inline constexpr auto kGatewayRegistrationVar = "NEVERD_HARNESS_REGISTRATION";

/// Return an error or a refreshed provider list without command arguments.
QVariantMap toolCommand(const QString &home, const QStringList &arguments);
QVariantList gatewayClients(const QString &command,
                            const QStringList &arguments);
/// Reconcile an interrupted batch under the workspace lock. No client writes.
void recoverGatewayBackups(const QString &home);
/// Review backup indexes and restore or undo a batch of gateway edits.
QVariantMap gatewayBackups(const QStringList &request, const QString &command,
                           const QStringList &arguments);
/// Inspect, add or withdraw this workspace's own gateway registration.
/// A displayed path is a precondition, never a caller-selected write target.
/// Never expose client settings on the wire. An optional local-only probe
/// receives a single isolated, verified registration; no grants or approvals.
QVariantMap manageGatewayClient(const QString &action, const QString &client,
                                const QString &command,
                                const QStringList &arguments,
                                QByteArray *probe = nullptr,
                                const QString &expectedPath = {},
                                const QString &selection = {},
                                const QString &revision = {});
int runToolCommand(const QString &home, const QStringList &arguments);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_TOOLCOMMANDS_H
