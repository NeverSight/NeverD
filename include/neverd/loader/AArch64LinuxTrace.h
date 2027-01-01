//===- AArch64LinuxTrace.h - Linked arm64 kernel names  --------*- C++ -*-===//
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

/// Sorted (field, string) pairs for trace_event_class::system and a proven
/// trace_event_fields::name alias. Numeric adjacency alone is not ownership.
std::vector<std::pair<va_t, va_t>>
aarch64LinuxTraceSystemPointers(const BinaryImage &Image);

/// As above, including trace_eval_map::system, kernel_param::name and
/// proven references to kparam_array descriptors. An untyped pointer
/// to the same address is never included.
std::vector<std::pair<va_t, va_t>>
aarch64LinuxMetadataObjectPointers(const BinaryImage &Image);

} // namespace neverd

#endif // NEVERD_LOADER_AARCH64LINUXTRACE_H
