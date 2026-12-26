//===- DWARFReaderPool.h - Reading DIEs from several threads ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lends the workers that ask for functions' DIEs after loading a reader
/// each.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_DWARFREADERPOOL_H
#define NEVERD_LIB_DEBUG_DWARFREADERPOOL_H

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace llvm {
class DWARFDie;
} // namespace llvm

namespace neverd {

/// Reads DIEs of one object for any number of threads.  A DWARFContext fills
/// its caches as it is read, so no two reads share one: each borrows a reader
/// with a context of its own.  A context also keeps every DIE of the units it
/// has read, so a reader starts a new one when those grow past
/// limits::debug::kDWARFReaderUnitBytes.
class DWARFReaderPool {
public:
  /// \p Object is the image of the object file, which outlives the pool, and
  /// \p LargestUnit the length of the longest unit in its .debug_info: no
  /// more readers are made than may each hold a unit of that length within
  /// limits::debug::kDWARFReadersUnitBytes, but always one.
  DWARFReaderPool(llvm::MemoryBufferRef Object, uint64_t LargestUnit);
  ~DWARFReaderPool();

  /// Calls \p Use with the DIE at \p Offset in .debug_info, or with an invalid
  /// one where no unit has a DIE there.  The DIE is \p Use's until it returns.
  void withDIE(uint64_t Offset, llvm::function_ref<void(llvm::DWARFDie)> Use);

private:
  struct Reader;

  std::unique_ptr<Reader> borrow(uint64_t Offset);
  void giveBack(std::unique_ptr<Reader> Borrowed);
  unsigned mostReaders() const;

  const llvm::MemoryBufferRef Object;
  const uint64_t LargestUnit;

  std::mutex Mutex;
  std::condition_variable GivenBack;
  /// The readers no read uses, the one given back last at the end.
  std::vector<std::unique_ptr<Reader>> Idle;
  /// How many readers there are, idle or not.
  unsigned Made = 0;
};

} // namespace neverd

#endif // NEVERD_LIB_DEBUG_DWARFREADERPOOL_H
