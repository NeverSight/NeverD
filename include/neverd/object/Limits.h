//===- Limits.h - Version 1 object inspection limits -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_OBJECT_LIMITS_H
#define NEVERD_OBJECT_LIMITS_H

#include <cstdint>

namespace neverd::object::limits {
/// Maximum Build.version JSON input, shared with the offline UE tool.
inline constexpr uint64_t kMaxUnrealManifestBytes = 64u << 10;
inline constexpr unsigned kPageSize = 100;
inline constexpr unsigned kMaxPageRows = 256;
/// Number of independently paged tables in a single inspection request.
inline constexpr unsigned kMaxTablePages = 32;
inline constexpr uint64_t kMaxByteRequest = 4096;
inline constexpr uint64_t kInlineBytes = 32;
inline constexpr unsigned kMaxOperations = 64;
inline constexpr unsigned kMaxAffectedRanges = 256;
inline constexpr unsigned kMaxFieldBytes = 4096;
inline constexpr uint64_t kMaxRequestBytes = 2u << 20;
/// The entries of a PE image's resource tree, and the messages of one
/// message table, that a report reads.
inline constexpr unsigned kMaxResourceEntries = 1u << 16;
inline constexpr unsigned kMaxResourceMessages = 1u << 16;
/// The controls of one dialog, and the items and nesting of one menu, that
/// a report reads.
inline constexpr unsigned kMaxDialogControls = 1u << 12;
inline constexpr unsigned kMaxMenuItems = 1u << 14;
inline constexpr unsigned kMaxMenuDepth = 16;
/// The values of a PARAM.SFO and the entries of a PlayStation package a
/// report reads, and the largest file decrypted out of a debug package.
inline constexpr unsigned kMaxSFOValues = 4096;
inline constexpr unsigned kMaxPackageEntries = 1u << 16;
inline constexpr uint64_t kMaxPackageFileBytes = uint64_t(1) << 30;
/// The highest sample rate a sound may give, and the most pictures and
/// sounds the media table lists of one file.
inline constexpr uint32_t kMaxSampleRate = 192000;
inline constexpr unsigned kMaxMediaItems = 1u << 16;
} // namespace neverd::object::limits

#endif // NEVERD_OBJECT_LIMITS_H
