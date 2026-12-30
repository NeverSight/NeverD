//===- CollaborationProfile.h - Standalone Collab inputs -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A trusted local connection profile for the CLI and terminal. The token
/// is read only when connecting, never stored in settings or argument lists.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_CLIENT_COLLABORATIONPROFILE_H
#define NEVERD_TOOLS_HARNESS_CLIENT_COLLABORATIONPROFILE_H

#include <QVariantMap>
#include <optional>

namespace neverd::harness {
struct CollaborationProfile {
  QVariantMap Channel, Agent;
  static std::optional<CollaborationProfile> load(const QString &path);
  static QVariantMap connection(const QVariantMap &channel);
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_CLIENT_COLLABORATIONPROFILE_H
