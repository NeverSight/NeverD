//===- LinuxFileOptions.h - Explicit memory file inputs --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXFILEOPTIONS_H
#define NEVERD_EMULATION_LINUXFILEOPTIONS_H

#include "neverd/emulation/Limits.h"
#include "neverd/emulation/LinuxDeviceOptions.h"
#include "neverd/emulation/LinuxTimeOptions.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace neverd::emulation {
/// Results observed for this workload on an initial regular file. A list
/// describes visibility and order, independently of any named read result.
/// Positive error numbers represent failures. Empty bytes and empty lists
/// are successful observations.
struct LinuxExtendedAttributes {
  using Value = std::variant<std::vector<uint8_t>, uint32_t>;
  std::map<std::string, Value> Queries;
  std::variant<std::monostate, std::vector<std::string>, uint32_t> List;
};

/// Fixed observations for a regular memory file, independent of its bytes.
/// Device uses Linux's encoded 32-bit device number. No host state is read.
struct LinuxFileMetadata {
  uint32_t Device = 0;
  uint64_t Inode = 0;
  uint32_t Mode = 0;
  uint32_t LinkCount = 0;
  uint32_t UID = 0;
  uint32_t GID = 0;
  uint64_t Size = 0;
  uint32_t BlockSize = 0;
  uint64_t Blocks = 0;
  LinuxTimespec AccessTime;
  LinuxTimespec ModificationTime;
  LinuxTimespec ChangeTime;
};

/// Opt-in noatime tmpfs directory provider. Parents are existing directory
/// snapshots with authorized ancestor traversal, no ACLs or security hooks.
/// New children inherit this provider. Credentials are the Linux workload's
/// fixed UID/GID; neither permissions nor timestamps come from the host.
struct LinuxDirectoryCreationOptions {
  std::map<std::string, LinuxFileMetadata> Parents;
  /// Initial creation mask shared by the guest process's threads.
  uint32_t Umask = 0022;
  uint32_t Limit = 64;
};

/// One noatime shmem provider for anonymous data files. Each successful
/// creation consumes one slot permanently and reserves its byte limit.
struct LinuxMemFDOptions {
  uint32_t Device = 0;
  uint64_t WriteLimit = 0;
  uint32_t Count = 1;
};

/// Each future object reserves its own maximum byte extent. A retired object
/// keeps its charged reservation; a later creation never reuses its identity.
struct LinuxFileCreationReservation {
  uint64_t WriteLimit = 0;
  uint32_t Count = 1;
};

/// Separate bounded grants for regular-file creation at exact paths. Counts
/// default to one and their sum cannot exceed MaxFiles. Parents require the
/// explicit noatime tmpfs provider; every generation has a distinct identity.
struct LinuxFileCreationOptions {
  static constexpr uint32_t MaxFiles =
      limits::emulation::kMaxLinuxFileCreations;
  std::map<std::string, LinuxFileCreationReservation> Files;
};

/// Separate opt-in for bounded same-directory regular-file renames. Parents
/// refer to the explicit noatime tmpfs directory provider. Both endpoints
/// stay inside the guest. Each file must be tracked and have a single link.
struct LinuxFileRenameOptions {
  static constexpr uint32_t MaxParents =
      limits::emulation::kMaxLinuxFileRenameParents;
  static constexpr uint32_t MaxOperations =
      limits::emulation::kMaxLinuxFileRenames;
  std::set<std::string> Parents;
  uint32_t Limit = MaxOperations;
  /// Permit moving over or exchanging with an existing regular file.
  bool ReplaceExisting = false;
};

/// Separate opt-in for removing names of single-link tracked regular files.
/// Parents require explicit persistent directories and noatime tmpfs metadata.
/// Open files retain the unlinked object. Advanced directory cursors and
/// captured mappings still prevent removal.
struct LinuxFileUnlinkOptions {
  static constexpr uint32_t MaxParents =
      limits::emulation::kMaxLinuxFileUnlinkParents;
  static constexpr uint32_t MaxOperations =
      limits::emulation::kMaxLinuxFileUnlinks;
  std::set<std::string> Parents;
  uint32_t Limit = MaxOperations;
};

/// Explicit identity for the bounded live proc view. Unknown status fields
/// are omitted, rather than inferred from the host or an Android version.
struct LinuxProcMapping {
  uint64_t Address = 0, Size = 0, Offset = 0, Inode = 0;
  uint32_t Device = 0;
  bool Shared = false;
  std::string Path;
};
struct LinuxProcOptions {
  std::string Name;
  uint32_t ParentPID = 0;
  /// Optional guest backing identities for initial mapped RAM. Permissions
  /// come from AddressSpace; munmap retires identities before address reuse.
  std::vector<LinuxProcMapping> Mappings;
  /// Visible supplementary GIDs in getgroups order. Absence carries no
  /// observation, while an empty list explicitly declares no groups.
  std::optional<std::vector<uint32_t>> Groups;
  /// Job control IDs shared by all threads of the guest process.
  std::optional<uint32_t> ProcessGroupID, SessionID;
};

/// Closed initial file catalogue for Linux ELF64 and Android workloads.
/// Keys are canonical absolute guest paths, never host paths. Each open has
/// its own cursor; all guest threads share the workload's descriptor table.
struct LinuxFileOptions {
  std::map<std::string, std::vector<uint8_t>> Files;
  /// Bytes a pipe on descriptor 0 holds, followed by end of file. Absent input
  /// is unknown: reading it stops instead of inventing data or end of file.
  std::optional<std::vector<uint8_t>> StandardInput;
  /// Optional status observations for the pipes on descriptors 0, 1 and 2.
  /// Absent metadata is unknown. A declared pipe answers terminal queries.
  std::map<uint32_t, LinuxFileMetadata> StreamMetadata;
  /// Exclusive descriptor ceiling, including initially reserved 0, 1 and 2.
  /// Also supplies the guest RLIMIT_NOFILE bound for admitted ppoll requests.
  uint32_t DescriptorLimit = 256;
  /// Optional status observations keyed by an existing Files path. Absent
  /// metadata is unknown. These observations do not change catalogue access.
  std::map<std::string, LinuxFileMetadata> Metadata;
  /// Keyed by the same initial identity as Files and Metadata, even after
  /// rename or unlink. Missing queries are unobserved.
  std::map<std::string, LinuxExtendedAttributes> ExtendedAttributes;
  /// Immutable link target bytes, without a trailing NUL, for readlink queries.
  /// Keys share the Files namespace. Targets are observations, not host paths;
  /// traversal, link metadata and descriptor-backed links remain unmodeled.
  std::map<std::string, std::vector<uint8_t>> SymbolicLinks;
  /// Explicit device sessions in the same closed namespace. These are input
  /// contracts, not inferred drivers, regular files, or host device handles.
  std::map<std::string, LinuxDeviceOptions> Devices;
  /// Additional empty directories. Catalogue parents already denote dirs.
  /// Directory enumeration assigns workload-local inode identities when no
  /// explicit regular-file inode is supplied; these are not host observations.
  std::vector<std::string> Directories;
  /// Linked, reachable guest cwd, explicitly present in Directories (or root).
  /// Absent means unknown. This does not enable chdir or relative path walks.
  std::optional<std::string> WorkingDirectory;
  std::optional<LinuxDirectoryCreationOptions> DirectoryCreation;
  /// Opt-in live /proc/self/fd links and enumeration, owned by the FD table.
  /// Other proc entries remain explicit inputs, not inferred kernel state.
  bool DynamicProcFDs = false;
  /// Live maps, task/status and fdinfo, plus FD links. Mount and inode numbers
  /// are workload-local identities. The status view contains modeled fields.
  std::optional<LinuxProcOptions> DynamicProc;
  /// Writable existing memory files and their maximum byte extents. An absent
  /// grant is unsupported, not an inferred permission or filesystem error.
  /// Reservations count against the file byte budget. No host file is changed.
  std::map<std::string, uint64_t> WriteLimits;
  /// Opt-in noatime, page-backed memory files with complete initial metadata.
  /// Track allocated 4 KiB pages and realtime mtime/ctime after
  /// writes/truncate. Requires dense initial bytes/blocks, no set-ID bits and a
  /// realtime clock.
  std::set<std::string> TrackWriteMetadata;
  /// Optional bounded entry/exit observations at the common ioctl boundary.
  /// Capture failures never supply guest bytes or change service semantics.
  std::optional<LinuxIoctlTraceOptions> IoctlTrace;
  std::optional<LinuxFileCreationOptions> FileCreations;
  std::optional<LinuxFileRenameOptions> FileRenames;
  std::optional<LinuxFileUnlinkOptions> FileUnlinks;
  std::optional<LinuxMemFDOptions> MemFD;
};
} // namespace neverd::emulation
#endif
