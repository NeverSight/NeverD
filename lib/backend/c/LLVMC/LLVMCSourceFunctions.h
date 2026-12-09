//===- LLVMCSourceFunctions.h - Selected definition closure -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Select one native function and the source-only bodies it depends on.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_LLVMC_SOURCEFUNCTIONS_H
#define NEVERD_BACKEND_C_LLVMC_SOURCEFUNCTIONS_H

#include "neverd/backend/llvm/AArch64/LLVMIndirectResult.h"
#include "neverd/backend/llvm/LLVMSourceBody.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/backend/llvm/WindowsSEHEmulatedFrame.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"

namespace neverd::llvmc {

class SourceFunctions {
public:
  explicit SourceFunctions(const llvm::Function *Only = nullptr)
      : WholeModule(!Only) {
    if (!Only)
      return;
    Selected.push_back(Only);
    Members.insert(Only);
    for (size_t I = 0; I != Selected.size(); ++I) {
      // The body a native entry branches to is part of it
      // (stateAArch64IndirectResults).
      if (const llvm::Attribute Entry =
              Selected[I]->getFnAttribute(kAArch64IndirectResultEntry);
          Entry.isValid())
        if (const llvm::Function *Body = Selected[I]->getParent()->getFunction(
                Entry.getValueAsString().split(':').second);
            Body && !Body->isDeclaration() && Members.insert(Body).second)
          Selected.push_back(Body);
      // The funclets a function's Microsoft C++ tables name are parts of it
      // (emitSourceMsvcCxx).
      if (const llvm::MDNode *Funclets =
              Selected[I]->getMetadata(windows_eh_md::MsvcSourceFunclets))
        for (const llvm::MDOperand &Part : Funclets->operands())
          if (const auto *Funclet =
                  llvm::mdconst::dyn_extract_or_null<llvm::Function>(Part);
              Funclet && !Funclet->isDeclaration() &&
              Members.insert(Funclet).second)
            Selected.push_back(Funclet);
      for (const auto &Instruction : llvm::instructions(Selected[I])) {
        const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Instruction);
        const auto *Callee = Call ? Call->getCalledFunction() : nullptr;
        if (const auto *Pad = llvm::dyn_cast<llvm::CatchPadInst>(&Instruction);
            Pad && Pad->arg_size())
          Callee = llvm::dyn_cast<llvm::Function>(
              Pad->getArgOperand(0)->stripPointerCasts());
        if (Callee && !Callee->isDeclaration() &&
            Callee->hasFnAttribute(LLVMSourceBody) &&
            Members.insert(Callee).second)
          Selected.push_back(Callee);
        // A source body passed to a call, as the thunk of an exception
        // support call is, is part of the unit as one it calls is.
        if (Call)
          for (const llvm::Value *Argument : Call->args())
            if (const auto *Passed = llvm::dyn_cast<llvm::Function>(
                    Argument->stripPointerCasts());
                Passed && !Passed->isDeclaration() &&
                Passed->hasFnAttribute(LLVMSourceBody) &&
                Members.insert(Passed).second)
              Selected.push_back(Passed);
      }
    }
  }

  /// A filter adapter (sehFilterAdapterName) prints as the call of the
  /// filter it adapts, not as a function of its own.
  bool contains(const llvm::Function &Function) const {
    return WholeModule ? !isSEHFilterAdapter(Function)
                       : Members.contains(&Function);
  }
  llvm::ArrayRef<const llvm::Function *> selected() const { return Selected; }

private:
  bool WholeModule;
  llvm::SmallVector<const llvm::Function *, 4> Selected;
  llvm::SmallPtrSet<const llvm::Function *, 4> Members;
};

} // namespace neverd::llvmc

#endif // NEVERD_BACKEND_C_LLVMC_SOURCEFUNCTIONS_H
