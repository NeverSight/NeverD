//===- MedLLVMIndexConstraint.h - Index proofs' function view --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the LLVM emitter's two index-constraint proofs read of a function
/// whole: its blocks by id, the block of each operation, each block's
/// predecessors as the successor lists give them, the blocks an exceptional
/// edge enters and the definitions of each value. It depends on the function
/// alone, so emitFunc keeps one view while it emits that function. Each proof
/// still charges the walks the view stands for to its own node budget, so a
/// kept view changes no proof.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_RESOLVE_INDEX_CONSTRAINT_H
#define NEVERD_BACKEND_LLVM_RESOLVE_INDEX_CONSTRAINT_H

#include "neverd/ir/med/MedIR.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace neverd::index_constraint {

/// One SSA value as the index proofs tell values apart.
inline auto valueKey(const MedVar &V) {
  const uint64_t Storage =
      V.Kind == MedVar::Reg || V.Kind == MedVar::Param ? V.RegOff
      : V.Kind == MedVar::Stack ? static_cast<uint64_t>(V.StackOff)
                                : 0;
  return std::make_tuple(V.Kind, V.TheArch, V.RenameTag, V.Id, V.SSAVer, V.Size,
                         Storage);
}
using ValueKey = decltype(valueKey(std::declval<const MedVar &>()));

/// The last definition of a value, and how many the function holds.
struct Definition {
  const MedBlock *Block = nullptr;
  const PhiNode *Phi = nullptr;
  const MedOp *Op = nullptr;
  size_t Position = 0;
  unsigned Count = 0;
};

struct FunctionIndex {
  const MedFunc *Func = nullptr;
  /// Two blocks share an id: neither proof holds.
  bool DuplicateBlock = false;
  /// The nodes the predecessor proof visits walking every block and
  /// operation, and then every successor and exceptional edge.
  uint64_t BlockOpNodes = 0;
  uint64_t EdgeNodes = 0;
  /// The nodes the post-tested proof visits walking every block, PHI,
  /// operation, intrinsic output, edge and call clobber.
  uint64_t DefinitionNodes = 0;
  std::map<int, const MedBlock *> Blocks;
  std::unordered_map<const MedOp *, const MedBlock *> OpBlocks;
  std::map<int, std::set<int>> Incoming;
  std::set<int> ExceptionalIncoming;
  /// Empty when the post-tested walk exceeds the limit the view was built
  /// for, as that proof refuses before reading it.
  std::map<ValueKey, Definition> Definitions;
};

/// The view of \p Func. Tables a proof could not afford to walk within
/// \p NodeLimit nodes are left empty, as that proof refuses first.
FunctionIndex buildFunctionIndex(const MedFunc &Func, uint64_t NodeLimit);

} // namespace neverd::index_constraint

#endif // NEVERD_BACKEND_LLVM_RESOLVE_INDEX_CONSTRAINT_H
