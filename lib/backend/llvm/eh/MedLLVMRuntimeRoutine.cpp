//===- MedLLVMRuntimeRoutine.cpp - Routines the exception lowering names -===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "MedLLVMEHHelpers.h"

#include "neverd/backend/llvm/MedLLVMEmitter.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Module.h"

#include <string>

namespace neverd {

llvm::GlobalVariable *
MedLLVMEmitter::importPlaceholder(llvm::StringRef Name) const {
  const auto Found = ImportedSymbolPlaceholders.find(Name.str());
  return Found != ImportedSymbolPlaceholders.end() && Found->second &&
                 Found->second == Mod->getNamedValue(Name) &&
                 Found->second->isDeclaration()
             ? Found->second
             : nullptr;
}

bool MedLLVMEmitter::canDeclareRuntimeRoutine(
    llvm::StringRef Name, const llvm::FunctionType *Type) const {
  return importPlaceholder(Name) ||
         med_llvm_eh::canMaterializeExternalFunctionDeclaration(*Mod, Name,
                                                                Type);
}

llvm::FunctionCallee
MedLLVMEmitter::declareRuntimeRoutine(llvm::StringRef Name,
                                      llvm::FunctionType *Type) {
  llvm::GlobalVariable *const Placeholder = importPlaceholder(Name);
  if (Placeholder)
    Placeholder->setName(Name + ".import_data");
  llvm::FunctionCallee Routine = Mod->getOrInsertFunction(Name, Type);
  if (Placeholder) {
    Placeholder->replaceAllUsesWith(Routine.getCallee());
    Placeholder->eraseFromParent();
    ImportedSymbolPlaceholders.erase(Name.str());
  }
  return Routine;
}

} // namespace neverd
