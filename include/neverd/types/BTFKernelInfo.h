//===- BTFKernelInfo.h - Linked Linux kernel ABI information ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TYPES_BTFKERNELINFO_H
#define NEVERD_TYPES_BTFKERNELINFO_H

#include "neverd/types/BTFTypeImport.h"

namespace neverd::types {

/// Read the per-CPU section and the signature of _find_next_bit using
/// one validated type table. Section names borrow the original bytes.
/// A missing or ambiguous function leaves the ABI unspecified. The image
/// owner must still verify that the selected kernel exports the function.
struct BTFKernelInfo {
  std::optional<BTFDataSection> PerCPU;
  std::optional<unsigned> NextBitArgs;
};

llvm::Expected<BTFKernelInfo> readBTFKernelInfo(llvm::ArrayRef<uint8_t> Bytes,
                                                bool FlatImage,
                                                unsigned WordBytes);

} // namespace neverd::types

#endif // NEVERD_TYPES_BTFKERNELINFO_H
