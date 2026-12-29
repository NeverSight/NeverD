//===- WindowsRegistrationFramePrivate.h - PE32 callback planning ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_X86_WINDOWSREGISTRATIONFRAMEPRIVATE_H
#define NEVERD_BACKEND_LLVM_X86_WINDOWSREGISTRATIONFRAMEPRIVATE_H

#include "neverd/backend/llvm/WindowsRegistrationFrame.h"
#include "neverd/backend/llvm/X86/X86RegistrationCatchStack.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>

namespace llvm {
class Argument;
class CallInst;
class DataLayout;
class Instruction;
class IRBuilderBase;
class LoadInst;
class ReturnInst;
class Value;
class User;
} // namespace llvm

namespace neverd::x86_registration {

/// Internal preflight state. Only the batch outliner commits checked plans,
/// after every request has passed closure, frame and stack validation.
struct CallbackPlan {
  const X86RegistrationCallbackRequest *Request = nullptr;
  X86RegistrationCallbackFrame Frame;
  std::set<llvm::AllocaInst *> Needed;
  std::set<llvm::Argument *> Arguments;
  std::vector<llvm::Instruction *> Recipes;
  std::map<llvm::StoreInst *, X86RegistrationRootKind> Seeds;
  std::set<llvm::AllocaInst *> PrivateSlots;
};

llvm::Error reject(llvm::StringRef Detail);
/// The unique definition of a runtime register in the callback entry.
llvm::StoreInst *rootStore(llvm::AllocaInst &Slot, llvm::BasicBlock &Entry,
                           size_t &WorkUsed);
/// Materialize the ESP of a callback after checkPrivateStack succeeds.
llvm::Value *createPrivateStack(const X86RegistrationCallbackFrame &Frame,
                                llvm::IRBuilderBase &Builder);
llvm::Value *filterResult(const llvm::ReturnInst &Return,
                          bool SourceProjection = false);
bool isStaticEntryAlloca(const llvm::AllocaInst &Slot,
                         const llvm::Function &Parent);
bool isPrivateSlotInitializer(const llvm::User *User,
                              const llvm::AllocaInst &Slot,
                              bool SourceProjection = false);
/// Emitter-private SSA transport for one exact callback stack displacement.
struct RegistrationStackCopy {
  int64_t Offset = 0;
  std::set<llvm::StoreInst *> Definitions;
  std::set<llvm::LoadInst *> Loads;
};
llvm::Error validateRegistrationStackCopies(
    llvm::BasicBlock &Entry, const std::set<llvm::BasicBlock *> &Body,
    const std::map<llvm::AllocaInst *, RegistrationStackCopy> &Copies,
    const std::map<llvm::Value *, int64_t> &Offsets, size_t &Work,
    llvm::ArrayRef<X86RegistrationCatchStackResume> Resumes);
/// Bound the bytes a direct source helper may access through its sole
/// argument. Reject every other observable use of the argument address.
std::optional<uint64_t> privateStackArgumentBytes(const llvm::CallInst &Call,
                                                  size_t &Work);
llvm::Error checkPrivateStack(
    const llvm::DataLayout &Layout, llvm::BasicBlock &Entry,
    const std::set<llvm::BasicBlock *> &Body,
    const std::map<llvm::StoreInst *, X86RegistrationRootKind> &Seeds,
    X86RegistrationCallbackFrame &Frame,
    std::set<llvm::AllocaInst *> &PrivateSlots, size_t &WorkUsed,
    const std::set<llvm::StoreInst *> *SourceStores = nullptr,
    llvm::ArrayRef<X86RegistrationCatchStackResume> Resumes = {},
    std::set<const llvm::StoreInst *> *PrivateStores = nullptr,
    bool SourceProjection = false);
llvm::Expected<CallbackPlan>
prepareCallback(llvm::Function &Parent,
                const X86RegistrationCallbackRequest &Request, size_t &WorkUsed,
                bool SourceProjection = false);

} // namespace neverd::x86_registration

#endif // NEVERD_BACKEND_LLVM_X86_WINDOWSREGISTRATIONFRAMEPRIVATE_H
