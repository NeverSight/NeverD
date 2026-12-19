//===- StackProbeIndex.h - Stack-probe helpers of an image -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIBC_STACKPROBEINDEX_H
#define NEVERD_LIBC_STACKPROBEINDEX_H

#include "neverd/libc/LibCNames.h"

#include <map>
#include <optional>

namespace neverd {

struct BinaryImage;

namespace libc {

/// The bytes the -pg profiling hook whose entry is \p Target pops off its
/// caller's stack (ProfilingHookRoutines.inc): 0 for a hook that pops none,
/// nullopt when \p Target is no hook for \p Img's format and architecture.
/// The hook is an import called at its veneer, or at the address a
/// relocatable object's undefined symbol stands at; a routine the image
/// defines has its body analyzed instead.
std::optional<uint8_t> profilingHookPops(const BinaryImage &Img, va_t Target);

/// stackProbeEffect() and profilingHookPops(), the helpers a compiler calls
/// that change nothing the program observes, for one operation on an
/// unchanged image.  The live lookups scan every export, symbol and import
/// for each call they are asked about.  Only an address that one of them
/// names as a helper can be one, so those few are decided once.  The owner
/// must outlive its readers; a different image uses the live lookups.
class StackProbeIndex {
public:
  explicit StackProbeIndex(const BinaryImage &Img);
  std::optional<StackProbeEffect> effect(const BinaryImage &Img,
                                         va_t Target) const;
  std::optional<uint8_t> profilingHookPops(const BinaryImage &Img,
                                           va_t Target) const;

private:
  const BinaryImage *Image;
  std::map<va_t, StackProbeEffect> Probes;
  std::map<va_t, uint8_t> ProfilingHooks;
  bool MayDecodeProfilingHook = false;
};

/// stackProbeEffect() answered through \p Index when one is available.
std::optional<StackProbeEffect> stackProbeEffect(const BinaryImage &Img,
                                                 va_t Target,
                                                 const StackProbeIndex *Index);

/// profilingHookPops() answered through \p Index when one is available.
std::optional<uint8_t> profilingHookPops(const BinaryImage &Img, va_t Target,
                                         const StackProbeIndex *Index);

} // namespace libc
} // namespace neverd

#endif // NEVERD_LIBC_STACKPROBEINDEX_H
