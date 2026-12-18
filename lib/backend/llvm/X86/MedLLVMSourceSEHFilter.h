//===- MedLLVMSourceSEHFilter.h - Source filter outlining -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preflight an owned filter and retain its parent storage explicitly in C.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_X86_MEDLLVMSOURCESEHFILTER_H
#define NEVERD_BACKEND_LLVM_X86_MEDLLVMSOURCESEHFILTER_H

#include "WindowsRegistrationFramePrivate.h"

namespace neverd::x86_registration {

/// Outlining consumes the temporary result. A refused projection must not
/// retain dead filter results in the unchanged parent CFG.
void discardSourceFilterResults(llvm::Function &Parent);

struct SourceFilterPlan {
  CallbackPlan Callback;
  std::vector<llvm::Value *> Captures;
  std::vector<llvm::AllocaInst *> PrivateSlots;
  std::vector<llvm::StoreInst *> Initializers;
  std::vector<llvm::StoreInst *> PrivateWrites;
};

/// Filters share an immutable parent during preflight. Charge the same
/// per-filter bound even when the size of its entry is already known.
struct SourceFilterWork {
  size_t Used = 0;
  size_t EntrySize = 0;
};

/// Request must outlive the returned plan. All checks precede mutation.
llvm::Expected<SourceFilterPlan>
prepareSourceFilter(llvm::Function &Parent,
                    const X86RegistrationCallbackRequest &Request,
                    SourceFilterWork &Work);

struct SourceFilter {
  llvm::Function *Function = nullptr;
  std::vector<llvm::Value *> Captures;
};

/// Commit a preflighted plan. Original blocks stay until every scope commits.
SourceFilter commitSourceFilter(llvm::Function &Parent,
                                const SourceFilterPlan &Plan);

} // namespace neverd::x86_registration

#endif // NEVERD_BACKEND_LLVM_X86_MEDLLVMSOURCESEHFILTER_H
