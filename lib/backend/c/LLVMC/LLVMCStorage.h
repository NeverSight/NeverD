//===- LLVMCStorage.h - C object storage contracts -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared alignment spelling for LLVM local and global object declarations.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_LLVMC_STORAGE_H
#define NEVERD_BACKEND_C_LLVMC_STORAGE_H

#include "neverd/ir/NdTypes.h"

#include "llvm/IR/DataLayout.h"
#include "llvm/Support/Alignment.h"

#include <string>

namespace neverd {
class DebugContext;
}

namespace neverd::llvmc {

inline std::string storageAlignment(llvm::Type *Type,
                                    const llvm::DataLayout &Layout,
                                    llvm::Align Alignment) {
  // Preserve explicit over-alignment without weakening the C object's natural
  // alignment. Locals, globals and their forward declarations share this rule.
  if (Alignment <= Layout.getABITypeAlign(Type))
    return {};
  return "_Alignas(" + std::to_string(Alignment.value()) + ") ";
}

/// The bytes a frame record member of type \p Ty (`uint64_t` when null)
/// takes; zero when it cannot be a member. A member is an integer or a record
/// whose declaration places its fields, or an array of either.
uint64_t frameMemberSize(const TypeRef &Ty);

/// The alignment the frame offset of that member needs for C to place it
/// there.
uint64_t frameMemberAlignment(const TypeRef &Ty);

/// Completes the record \p Ty is or points to, and those its fields are or
/// point to, from the debug information.
void completeDisplayRecord(DebugContext *Dbg, const TypeRef &Ty);

} // namespace neverd::llvmc

#endif
