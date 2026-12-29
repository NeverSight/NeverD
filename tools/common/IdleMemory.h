//===- IdleMemory.h - Return idle host pages ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Only a process owner may purge its allocators. This releases no live SDK
/// state and deliberately stays out of libneverd and embedded sessions.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_IDLEMEMORY_H
#define NEVERD_TOOLS_COMMON_IDLEMEMORY_H

#include <cstddef>

#ifdef NEVERD_HAS_MIMALLOC
#include <mimalloc.h>
#endif
#if defined(__GLIBC__)
#include <malloc.h>
#elif defined(__APPLE__) && !defined(NEVERD_HAS_MIMALLOC)
#include <malloc/malloc.h>
#endif

namespace neverd::tools {
inline void releaseUnusedMemory() {
#ifdef NEVERD_HAS_MIMALLOC
  if (mi_option_get(mi_option_purge_delay) >= 0)
    mi_collect(true);
#endif
#if defined(__GLIBC__)
  // A shared library may still bind malloc to libc even when the executable
  // links mimalloc. Each allocator can only return pages from its own heap.
  malloc_trim(0);
#elif defined(__APPLE__) && !defined(NEVERD_HAS_MIMALLOC)
  malloc_zone_pressure_relief(nullptr, 0);
#endif
}
} // namespace neverd::tools

#endif // NEVERD_TOOLS_COMMON_IDLEMEMORY_H
