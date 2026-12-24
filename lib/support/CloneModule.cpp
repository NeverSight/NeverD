//===- CloneModule.cpp - Copy a lifted LLVM module ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/CloneModule.h"

#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Module.h"
#include "llvm/Transforms/Utils/Cloning.h"

#include <utility>
#include <vector>

namespace neverd {

std::unique_ptr<llvm::Module> cloneModule(const llvm::Module &Module) {
  llvm::ValueToValueMapTy Values;
  return cloneModule(Module, Values);
}

std::unique_ptr<llvm::Module> cloneModule(const llvm::Module &Module,
                                          llvm::ValueToValueMapTy &Values) {
  // Every block address starts as the address of a block that stands in for
  // the copy.  Copying the block's function maps the address to the copy's
  // own, which code copied before that function cannot see.
  std::vector<
      std::pair<const llvm::BasicBlock *, std::unique_ptr<llvm::BasicBlock>>>
      StandIns;
  for (const llvm::Function &Function : Module)
    for (const llvm::BasicBlock &Block : Function)
      if (const auto *Address = llvm::BlockAddress::lookup(&Block)) {
        auto &[Original, StandIn] = StandIns.emplace_back(
            &Block, llvm::BasicBlock::Create(Module.getContext()));
        Values[Address] =
            llvm::BlockAddress::get(Address->getType(), StandIn.get());
      }

  std::unique_ptr<llvm::Module> Copy = llvm::CloneModule(Module, Values);
  for (const auto &[Original, StandIn] : StandIns)
    StandIn->replaceAllUsesWith(Values.lookup(Original));
  return Copy;
}

} // namespace neverd
