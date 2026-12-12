//===- AArch64LinuxTrace.h - Linked arm64 event classes --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXTRACE_H
#define NEVERD_LOADER_AARCH64LINUXTRACE_H

#include "neverd/Common.h"

#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

/// Sorted (field, string) pairs for trace_event_class::system. Numeric
/// adjacency to another object does not make that object the field's owner.
std::vector<std::pair<va_t, va_t>>
aarch64LinuxTraceSystemPointers(const BinaryImage &Image);

} // namespace neverd

#endif // NEVERD_LOADER_AARCH64LINUXTRACE_H
