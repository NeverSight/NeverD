//===- NdMemoryNames.h - Memory effect spellings ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Names for the ordering and address space carried by a memory operation.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_NDMEMORYNAMES_H
#define NEVERD_IR_NDMEMORYNAMES_H

#include "neverd/ir/NdOps.h"

#include "llvm/Support/ErrorHandling.h"

namespace neverd {

inline const char *memoryOrderingName(NdMemoryOrdering Ordering) {
  switch (Ordering) {
  case NdMemoryOrdering::None:
    return "plain";
  case NdMemoryOrdering::Relaxed:
    return "relaxed";
  case NdMemoryOrdering::Acquire:
    return "acquire";
  case NdMemoryOrdering::Release:
    return "release";
  case NdMemoryOrdering::AcquireRelease:
    return "acq_rel";
  case NdMemoryOrdering::SequentiallyConsistent:
    return "seq_cst";
  }
  llvm_unreachable("unknown NeverD memory ordering");
}

inline const char *memoryAddressSpaceName(NdMemoryAddressSpace AddressSpace) {
  switch (AddressSpace) {
  case NdMemoryAddressSpace::Default:
    return "default";
  case NdMemoryAddressSpace::X86FS:
    return "fs";
  case NdMemoryAddressSpace::X86GS:
    return "gs";
  }
  llvm::report_fatal_error("unknown NeverD memory address space");
}

} // namespace neverd

#endif // NEVERD_IR_NDMEMORYNAMES_H
