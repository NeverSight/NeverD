//===- Limits.h - GDB remote protocol limits --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The bounds of a session with a GDB remote stub: retransmissions of a
/// refused packet, the bytes of a reply, of an object a qXfer read gives
/// and of a memory read, the files of a target description, the threads
/// and shared libraries listed, and the waits for a reply, for a run and
/// for a stub's command to end.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_REMOTE_LIMITS_H
#define NEVERD_REMOTE_LIMITS_H

#include <cstdint>

namespace neverd::limits::remote {
/// How often a packet the stub answers with '-' is sent again.
inline constexpr unsigned kMaxRetransmits = 3;
/// The most bytes a reply may take before its end.
inline constexpr uint64_t kMaxPacketBytes = 1u << 20;
/// The files a target description may include.
inline constexpr unsigned kMaxDescriptionFiles = 64;
/// The most bytes an object a qXfer read gives may take: a description
/// file, the auxiliary vector.
inline constexpr uint64_t kMaxObjectBytes = 1u << 20;
/// The most bytes one memory read asks for.
inline constexpr uint64_t kMaxMemoryBytes = 64u << 20;
/// The most threads a listing gives, and the most shared libraries.
inline constexpr unsigned kMaxThreads = 1u << 16;
inline constexpr unsigned kMaxLibraries = 1u << 16;
/// How long a stub's command may take to end once its input closes.
inline constexpr unsigned kCommandExitMilliseconds = 2000;
/// How long a reply may take, and a run to its next stop, by default.
inline constexpr unsigned kDefaultReplyMilliseconds = 5000;
inline constexpr unsigned kDefaultRunMilliseconds = 10000;
} // namespace neverd::limits::remote

#endif // NEVERD_REMOTE_LIMITS_H
