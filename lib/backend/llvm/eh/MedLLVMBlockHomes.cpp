//===- MedLLVMBlockHomes.cpp - The blocks one MedIR block becomes ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "MedLLVMBlockHomes.h"

#include "llvm/IR/CFG.h"
#include "llvm/IR/Function.h"

namespace neverd::med_llvm_eh {

std::optional<BlockHomes>
BlockHomes::build(llvm::Function &Function,
                  const std::map<int, llvm::BasicBlock *> &Entries) {
  BlockHomes Result;
  for (const auto &[Id, Block] : Entries)
    if (Block && Block->getParent() == &Function) {
      Result.Homes.try_emplace(Block, Id);
      Result.Entries.emplace(Id, Block);
    }
  // A block that begins no MedIR block continues the one it is reached from.
  for (const auto &[Id, Entry] : Result.Entries) {
    std::vector<llvm::BasicBlock *> Work{Entry};
    while (!Work.empty()) {
      llvm::BasicBlock *Block = Work.back();
      Work.pop_back();
      if (Block->empty() || !Block->back().isTerminator())
        return std::nullopt;
      for (llvm::BasicBlock *Next : llvm::successors(Block)) {
        const auto [Home, New] = Result.Homes.try_emplace(Next, Id);
        if (New)
          Work.push_back(Next);
        else if (Home->second != Id && Result.Entries.at(Home->second) != Next)
          return std::nullopt;
      }
    }
  }
  Result.recordLayout(Function);
  return Result;
}

void BlockHomes::recordLayout(llvm::Function &Function) {
  Layout.clear();
  Blocks.clear();
  for (llvm::BasicBlock &Block : Function) {
    Layout.push_back(&Block);
    if (const auto Home = Homes.find(&Block); Home != Homes.end())
      Blocks[Home->second].push_back(&Block);
  }
}

void BlockHomes::layOutTogether() {
  for (const auto &[Id, Own] : Blocks) {
    llvm::BasicBlock *Last = Entries.at(Id);
    for (llvm::BasicBlock *Block : Own)
      if (Block != Entries.at(Id)) {
        Block->moveAfter(Last);
        Last = Block;
      }
  }
  if (!Entries.empty())
    recordLayout(*Entries.begin()->second->getParent());
}

llvm::ArrayRef<llvm::BasicBlock *> BlockHomes::blocksOf(int Id) const {
  const auto Found = Blocks.find(Id);
  if (Found == Blocks.end())
    return {};
  return Found->second;
}

std::vector<llvm::BasicBlock *>
BlockHomes::blocksOf(const std::set<int> &Ids) const {
  std::vector<llvm::BasicBlock *> Found;
  for (llvm::BasicBlock *Block : Layout)
    if (const auto Home = Homes.find(Block);
        Home != Homes.end() && Ids.count(Home->second))
      Found.push_back(Block);
  return Found;
}

} // namespace neverd::med_llvm_eh
