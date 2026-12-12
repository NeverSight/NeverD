//===- AArch64LinuxBug.h - Early arm64 Linux BUG marker ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_AARCH64LINUXBUG_H
#define NEVERD_SUPPORT_AARCH64LINUXBUG_H

#include <cstdint>

namespace neverd {

/// Old arm64 BUG() emitted this entire undefined word, not a UDF imm16.
/// Only a checked absolute __bug_table record establishes its meaning.
inline constexpr uint32_t kAArch64LegacyBugWord = 0xe7f001f2;

} // namespace neverd

#endif // NEVERD_SUPPORT_AARCH64LINUXBUG_H
