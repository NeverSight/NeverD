//===- MedLLVMGuardedAccesses.h - Memory accesses of guarded code -*- C++ -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Any load or store of guarded code can raise, and a handler runs with the
/// memory the accesses before the fault left. LLVM takes no plain access for
/// one that can raise: it drops a load nobody reads, merges two stores to one
/// place, and moves either past an access that faults. Clang's -EHa makes the
/// accesses of a `__try` volatile for that reason, and lifted IR does the same.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_LLVM_EH_MEDLLVMGUARDEDACCESSES_H
#define NEVERD_LIB_BACKEND_LLVM_EH_MEDLLVMGUARDEDACCESSES_H

#include <set>

namespace llvm {
class AllocaInst;
class BasicBlock;
} // namespace llvm

namespace neverd::med_llvm_eh {

/// Who sees the function's own frame at a fault, besides the function.
enum class FrameReaders {
  /// The function's own code behind its handlers.
  Handlers,
  /// A callback given the frame's address, which can change it as well.
  Callbacks,
};

/// Makes volatile each access of \p Protected code that can raise or that a
/// handler sees at a fault. \p Frame, which may be null, is the storage of the
/// function's own stack frame: no access to it raises. Where only the
/// function's own handlers read it, its loads stay plain, and so does a store
/// no code behind a handler can read. A register home, any other alloca, is
/// left alone, as no callback can name it, and so is a load of a global the
/// image maps, which cannot fault.
void makeGuardedAccessesVolatile(const std::set<llvm::BasicBlock *> &Protected,
                                 const llvm::AllocaInst *Frame,
                                 FrameReaders Readers);

} // namespace neverd::med_llvm_eh

#endif // NEVERD_LIB_BACKEND_LLVM_EH_MEDLLVMGUARDEDACCESSES_H
