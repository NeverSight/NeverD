//===- ClientListing.h - Live gateway discovery ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Evidence that an open registration requested the current tools/list.
/// Not client authentication, a list of approved tools, or an access grant.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_GATEWAY_CLIENTLISTING_H
#define NEVERD_TOOLS_HARNESS_GATEWAY_CLIENTLISTING_H

#include <QJsonArray>
#include <QLockFile>
#include <memory>

namespace neverd::harness {
QByteArray desktopRegistration();
std::unique_ptr<QLockFile> holdListing(const QString &home,
                                       const QByteArray &registration,
                                       const QJsonArray &tools);
bool hasListing(const QString &home, const QByteArray &registration,
                const QJsonArray &tools);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_GATEWAY_CLIENTLISTING_H
