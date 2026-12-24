//===- CloneModule.h - Copy a lifted LLVM module ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// llvm::CloneModule for modules of lifted code, whose functions may name each
/// other's blocks.  LLVM cannot copy an instruction that names a block of a
/// function further down the module: it stands a block without a parent in for
/// the one it has yet to copy, and reads that parent.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_CLONEMODULE_H
#define NEVERD_SUPPORT_CLONEMODULE_H

#include "llvm/Transforms/Utils/ValueMapper.h"

#include <memory>

namespace llvm {
class Module;
} // namespace llvm

namespace neverd {

/// A copy of \p Module.
std::unique_ptr<llvm::Module> cloneModule(const llvm::Module &Module);

/// The same, with \p Values holding what each value of \p Module became.
std::unique_ptr<llvm::Module> cloneModule(const llvm::Module &Module,
                                          llvm::ValueToValueMapTy &Values);

} // namespace neverd

#endif // NEVERD_SUPPORT_CLONEMODULE_H
