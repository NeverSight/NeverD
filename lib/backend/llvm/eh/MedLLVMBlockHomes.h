//===- MedLLVMBlockHomes.h - The blocks one MedIR block becomes -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exception tables guard machine code, which MedIR blocks stand for. A MedIR
/// block begins with one LLVM block and takes more where an operation needs a
/// flow of its own: the check in front of a division, a predicated
/// instruction, the default of a dispatch, the PHI copies of one edge. What
/// guards the MedIR block guards all of them.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_LLVM_EH_MEDLLVMBLOCKHOMES_H
#define NEVERD_LIB_BACKEND_LLVM_EH_MEDLLVMBLOCKHOMES_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"

#include <map>
#include <optional>
#include <set>
#include <vector>

namespace llvm {
class BasicBlock;
class Function;
} // namespace llvm

namespace neverd::med_llvm_eh {

class BlockHomes {
public:
  /// The homes of \p Function's blocks, where \p Entries names the block each
  /// MedIR block begins with. Nothing where the code of two MedIR blocks runs
  /// into one block that begins neither, or a block has no end yet.
  static std::optional<BlockHomes>
  build(llvm::Function &Function,
        const std::map<int, llvm::BasicBlock *> &Entries);

  /// Every block of \p Id in the function's layout order.
  llvm::ArrayRef<llvm::BasicBlock *> blocksOf(int Id) const;
  /// Every block of \p Ids in the function's layout order.
  std::vector<llvm::BasicBlock *> blocksOf(const std::set<int> &Ids) const;
  /// The MedIR block each block belongs to. One that no MedIR block leads to,
  /// as the block that sets the frame up, is not in it.
  const llvm::DenseMap<const llvm::BasicBlock *, int> &homes() const {
    return Homes;
  }
  /// The block each MedIR block of the function begins with.
  const std::map<int, llvm::BasicBlock *> &entries() const { return Entries; }
  /// Lays the blocks of each MedIR block out one behind the other. A range
  /// over neighbouring MedIR blocks is then one stretch of blocks, which C
  /// prints as one `__try`.
  void layOutTogether();

private:
  void recordLayout(llvm::Function &Function);

  llvm::DenseMap<const llvm::BasicBlock *, int> Homes;
  std::map<int, llvm::BasicBlock *> Entries;
  std::map<int, std::vector<llvm::BasicBlock *>> Blocks;
  std::vector<llvm::BasicBlock *> Layout;
};

} // namespace neverd::med_llvm_eh

#endif // NEVERD_LIB_BACKEND_LLVM_EH_MEDLLVMBLOCKHOMES_H
