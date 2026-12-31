//===- VariadicTail.h - Direct jumps before a Win64 tail -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_X86_VARIADICTAIL_H
#define NEVERD_IR_X86_VARIADICTAIL_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace neverd::detail {

/// Each forwarding entry has a single destination. Work outwards from
/// actual prologues so a cycle cannot establish its own variadic suffix.
/// A rejected jump also stops the proof for the entries that jump to it.
class VariadicTailPaths {
  std::map<va_t, std::vector<va_t>> Callers;
  std::vector<std::pair<va_t, int>> Known;

public:
  void addPrologue(va_t Entry, int First) {
    if (First > 0)
      Known.emplace_back(Entry, First);
  }

  void addJump(va_t Entry, va_t Target) { Callers[Target].push_back(Entry); }

  template <class Check> void visit(const Check &Accept) {
    for (size_t I = 0; I < Known.size(); ++I) {
      const auto [Target, First] = Known[I];
      const auto It = Callers.find(Target);
      if (It == Callers.end())
        continue;
      for (va_t Entry : It->second)
        if (Accept(Entry, Target, First))
          Known.emplace_back(Entry, First);
      Callers.erase(It);
    }
  }
};

inline bool isVariadicTailSetup(NdOp Op) {
  return Op == NdOp::COPY || Op == NdOp::INT_ZEXT || Op == NdOp::INT_SEXT ||
         Op == NdOp::INT_ADD || Op == NdOp::INT_SUB;
}

/// Return the last block only if the whole body is a single path of direct
/// jumps. Both IRs must agree on the edges, including a jump to a lower
/// address. The caller checks the operations and the final transfer.
template <class Block, class Address>
const Block *variadicTailBlock(llvm::ArrayRef<Block> Blocks, va_t Entry,
                               const Address &AddressOf) {
  if (Blocks.empty() || !Blocks.front().Preds.empty())
    return nullptr;
  const Block *B = &Blocks.front();
  if (Blocks.size() > 1 && B->StartAddr != Entry)
    return nullptr;

  std::map<int, const Block *> ById;
  std::set<va_t> Starts;
  for (const Block &Part : Blocks) {
    if (Part.Ops.empty() || !Part.ExceptionalPreds.empty() ||
        !Part.ExceptionalSuccs.empty())
      return nullptr;
    // The edge id and the machine jump must both name a unique block.
    if (Blocks.size() > 1 && (Part.Id < 0 || Part.StartAddr == InvalidVA ||
                              !ById.emplace(Part.Id, &Part).second ||
                              !Starts.insert(Part.StartAddr).second))
      return nullptr;
  }

  // A repeated block would require a second predecessor or a backedge
  // to the entry. Counting the jumps also rules out disconnected blocks.
  for (size_t Left = Blocks.size(); Left > 1; --Left) {
    const auto &Jump = B->Ops.back();
    if (B->Succs.size() != 1 || Jump.Opcode != NdOp::BRANCH ||
        Jump.NumInputs != 1 || !Jump.Inputs[0].isConst())
      return nullptr;
    for (const auto &Op : B->Ops)
      if (&Op != &Jump && !isVariadicTailSetup(Op.Opcode))
        return nullptr;
    const auto It = ById.find(B->Succs.front());
    if (It == ById.end())
      return nullptr;
    const Block *Next = It->second;
    if (Next->Preds.size() != 1 || Next->Preds.front() != B->Id ||
        Next->StartAddr != AddressOf(Jump.Inputs[0]))
      return nullptr;
    B = Next;
  }
  return B->Succs.empty() ? B : nullptr;
}

} // namespace neverd::detail

#endif // NEVERD_IR_X86_VARIADICTAIL_H
