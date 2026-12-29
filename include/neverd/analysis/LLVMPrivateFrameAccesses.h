//===- LLVMPrivateFrameAccesses.h - Lifted stack addresses ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_ANALYSIS_LLVMPRIVATEFRAMEACCESSES_H
#define NEVERD_ANALYSIS_LLVMPRIVATEFRAMEACCESSES_H

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>

namespace llvm {
class AllocaInst;
class Function;
class GetElementPtrInst;
class Module;
class PtrToIntInst;
} // namespace llvm
namespace neverd {
namespace frame_access {
#define LLVM_FRAME_VALUE(Name, Value) inline constexpr unsigned Name = Value;
#define LLVM_FRAME_NAME(Name, Text)                                            \
  inline constexpr llvm::StringLiteral Name(Text);
#include "neverd/analysis/LLVMPrivateFrameAccesses.def"
} // namespace frame_access

/// The storage of a lifted function's original frame.
struct PrivateFrame {
  llvm::AllocaInst *Object = nullptr;
  /// The address of the entry stack pointer's place in it, and that address
  /// as the number the lifted code computes with.
  llvm::GetElementPtrInst *End = nullptr;
  llvm::PtrToIntInst *EntrySP = nullptr;
  uint64_t EntryOffset = 0;
  uint64_t Bytes = 0;
};

/// The frame a lifted function sets up in its entry block, if it has one.
std::optional<PrivateFrame> findPrivateFrame(llvm::Function &F);

/// Restore pointer provenance for bounded constant accesses to a lifted
/// function's private frame before LLVM promotes the underlying storage.
bool canonicalizePrivateFrameAccesses(llvm::Module &Module);
} // namespace neverd

#endif
