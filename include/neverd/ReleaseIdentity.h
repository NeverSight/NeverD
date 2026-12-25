//===- ReleaseIdentity.h - Stamped product release identity -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The release identity compiled into every NeverD binary: the public
/// ReleaseId, the channel that produced it, and the git commit.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_RELEASEIDENTITY_H
#define NEVERD_RELEASEIDENTITY_H

#ifndef NEVERD_RELEASE_ID
#define NEVERD_RELEASE_ID "3389.0.1"
#endif
#ifndef NEVERD_RELEASE_CHANNEL
#define NEVERD_RELEASE_CHANNEL "dev"
#endif
#ifndef NEVERD_GIT_COMMIT
#define NEVERD_GIT_COMMIT "unknown"
#endif
#ifndef NEVERD_MAC_TEAM_ID
#define NEVERD_MAC_TEAM_ID ""
#endif

namespace neverd {

inline constexpr const char *ReleaseId = NEVERD_RELEASE_ID;
inline constexpr const char *ReleaseChannel = NEVERD_RELEASE_CHANNEL;
inline constexpr const char *GitCommit = NEVERD_GIT_COMMIT;
/// Empty on open-source and development builds; signed packages then skip
/// Team ID pinning and still require a Developer ID Installer signature.
inline constexpr const char *MacTeamId = NEVERD_MAC_TEAM_ID;

} // namespace neverd

#endif // NEVERD_RELEASEIDENTITY_H
