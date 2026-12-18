//===- LinuxGuest.h - What a worker's Linux guest starts with ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The environment a Linux process the worker emulates starts in: pipes on
/// its standard streams, the input it is given, every signal at its default
/// disposition, clocks that its sleeps advance, and for a dynamically linked
/// program its interpreter and the libraries it needs, read under a Linux
/// library root.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_NEVERD_WORKER_LINUXGUEST_H
#define NEVERD_TOOLS_NEVERD_WORKER_LINUXGUEST_H

#include "common/transport/Json.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace neverd::worker {
using transport::Json;

/// Lowercase hexadecimal of Bytes, two digits each.
std::string hexOf(std::string_view Bytes);

/// An ELF file's dependency report, as neverd_elf_dependencies_json gives it;
/// empty when the engine does not report dependencies.
using DependencyReader = std::function<Json(const std::filesystem::path &)>;

/// The Linux library root for Architecture: NEVERD_LINUX_LIBRARY_ROOT when
/// it is set, otherwise / on a Linux host of that architecture, otherwise
/// none.
std::optional<std::filesystem::path>
linuxLibraryRoot(std::string_view Architecture);

/// Declares Program's linux_files, linux_signals, linux_time and linux_kernel
/// inputs in Options: / as the working directory, pipes on the standard
/// streams, InputHex as standard input when given, every signal at its default
/// disposition with none blocked, realtime at UnixTime seconds since the epoch
/// in UTC with the monotonic clocks and boot time at a fixed uptime, all of
/// which a sleep advances without waiting, no CPU time used, rseq
/// absent, a fixed kernel identity for uname, and for a program that names an
/// interpreter, that interpreter and every library it needs, transitively,
/// read from the library directories under the library root. Throws Error when
/// a dynamically linked program is of an architecture without library
/// directories or has no root, names its interpreter or a library by a path
/// outside those directories, needs a file that is not under the root or is
/// not an ELF file of its architecture, or needs more bytes, with InputHex,
/// than the engine's file catalogue holds; nothing larger is read.
void declareLinuxGuest(Json &Options,
                       const std::optional<std::string> &InputHex,
                       std::int64_t UnixTime,
                       const std::filesystem::path &Program,
                       const DependencyReader &Read);
} // namespace neverd::worker
#endif // NEVERD_TOOLS_NEVERD_WORKER_LINUXGUEST_H
