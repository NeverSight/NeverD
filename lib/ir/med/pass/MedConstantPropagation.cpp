//===- MedConstantPropagation.cpp - Stable MedIR value propagation --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file Propagates invariant SSA constants and their width-view origins.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedConstantPropagation.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedScalarShapes.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {
using Key = std::tuple<MedVar::VarKind, int, int>;
// Constant operands never enter the definition map. Reserve that kind for
// sentinels so every nonconstant id/SSA version, including INT_MAX, stays
// legal.
struct ConstantKeyInfo : llvm::DenseMapInfo<Key> {
  static constexpr Key getEmptyKey() { return {MedVar::Const, -1, -1}; }
  static constexpr Key getTombstoneKey() { return {MedVar::Const, -2, -2}; }
};
Key key(const MedVar &Value) { return {Value.Kind, Value.Id, Value.SSAVer}; }

enum class Knowledge { Pending, Constant, Varying };
// Inputs remain in MedIR until the fixed point is complete and rewriting
// begins.
struct ConstantInputs {
  const MedVar *Single = nullptr;
  const PhiNode *Phi = nullptr;

  size_t size() const { return Phi ? Phi->Args.size() : (Single != nullptr); }
  const MedVar &operator[](size_t I) const {
    return Phi ? Phi->Args[I].second : *Single;
  }
};

struct ConstantNode {
  MedVar Output;
  ConstantInputs Inputs;
  llvm::SmallVector<ConstantNode *, 1> Users;
  // Resolved after the last node insertion.
  ConstantNode *SingleDefinition = nullptr;
  Knowledge State = Knowledge::Pending;
  MedVar Value;
  bool Queued = false;
  /// A width view of the single input. Null for a copy or a PHI.
  const MedOp *View = nullptr;
  /// The value passes through a width view on the way here.
  bool FromView = false;
};

bool transportsConstantInput(const MedOp &Op) {
  if (Op.RegistrationRoot != MedOp::RegistrationRootKind::None || Op.Dead ||
      Op.SourceCallHint || !Op.IntrinsicOutputs.empty() ||
      Op.MemoryOrdering != NdMemoryOrdering::None ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  if (Op.Opcode == NdOp::COPY)
    return Op.NumInputs == 1;
  if (!Op.Output.Size || Op.Output.Size > sizeof(uint64_t))
    return false;
  if (Op.Opcode == NdOp::SUBBYTES)
    return medScalarByteProjectionIsValid(Op) &&
           Op.Inputs[0].Size <= sizeof(uint64_t) &&
           !isAddressProvenance(Op.Inputs[1].Provenance);
  return (Op.Opcode == NdOp::INT_ZEXT || Op.Opcode == NdOp::INT_SEXT) &&
         Op.NumInputs == 1 && Op.Inputs[0].Size &&
         Op.Inputs[0].Size < Op.Output.Size;
}
} // namespace

std::optional<MedVar> medConstantView(const MedOp &View, const MedVar &Input) {
  if (View.Opcode == NdOp::COPY || !transportsConstantInput(View) ||
      !Input.isConst() || Input.Size != View.Inputs[0].Size ||
      isAddressProvenance(Input.Provenance))
    return std::nullopt;
  const unsigned InBits = Input.Size * 8u;
  uint64_t Bits = Input.ConstVal & llvm::maskTrailingOnes<uint64_t>(InBits);
  if (View.Opcode == NdOp::SUBBYTES)
    Bits >>= View.Inputs[1].ConstVal * 8;
  else if (View.Opcode == NdOp::INT_SEXT)
    Bits = llvm::SignExtend64(Bits, InBits);
  Bits &= llvm::maskTrailingOnes<uint64_t>(View.Output.Size * 8u);
  return MedVar::makeConst(Bits, View.Output.Size, Input.Provenance);
}

std::optional<uint64_t> medConstantShift(const MedOp &Op, uint64_t Value,
                                         uint64_t Count) {
  if (Op.NumInputs != 2 || Op.Inputs[0].Size > sizeof(Value) ||
      Op.Inputs[1].Size > sizeof(Count))
    return std::nullopt;
  // A scalar with no explicit size uses the full word. The count's own
  // width may be either smaller or larger than the shifted value's.
  const unsigned Bits = Op.Inputs[0].Size ? 8 * Op.Inputs[0].Size : 64;
  const auto Mask = llvm::maskTrailingOnes<uint64_t>(Bits);
  Value &= Mask;
  if (Op.Inputs[1].Size)
    Count &= llvm::maskTrailingOnes<uint64_t>(8 * Op.Inputs[1].Size);
  switch (Op.Opcode) {
  case NdOp::INT_LEFT:
    return Count >= Bits ? 0 : (Value << Count) & Mask;
  case NdOp::INT_RIGHT:
    return Count >= Bits ? 0 : Value >> Count;
  case NdOp::INT_ASHR: {
    const auto Amount = std::min<uint64_t>(Count, Bits - 1);
    return static_cast<uint64_t>(llvm::SignExtend64(Value, Bits) >> Amount) &
           Mask;
  }
  default:
    return std::nullopt;
  }
}

std::optional<bool> selfComparisonConstant(NdOp Opcode, const MedVar &A,
                                           const MedVar &B) {
  if ((A.Kind != MedVar::Reg && A.Kind != MedVar::Temp &&
       A.Kind != MedVar::Param && A.Kind != MedVar::Const) ||
      (!A.isConst() && A.Id < 0) || !A.Size || A.Size != B.Size || A != B)
    return std::nullopt;
  switch (Opcode) {
  case NdOp::INT_EQUAL:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESSEQUAL:
    return true;
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
  case NdOp::INT_SBOR:
    return false;
  default:
    return std::nullopt;
  }
}

namespace {
bool hasCompleteOrdinaryPredecessors(const MedBlock &Block,
                                     const std::set<int> &Incoming) {
  if (Block.Preds.empty() || Block.Preds.size() != Incoming.size())
    return false;
  llvm::SmallVector<int, 4> Predecessors(Block.Preds.begin(),
                                         Block.Preds.end());
  std::sort(Predecessors.begin(), Predecessors.end());
  return std::equal(Predecessors.begin(), Predecessors.end(), Incoming.begin());
}

bool hasCompleteOrdinaryPhiArguments(const PhiNode &Phi,
                                     const std::set<int> &Incoming) {
  if (Phi.ExceptionalEntry || !Phi.Output.Size ||
      Phi.Args.size() != Incoming.size())
    return false;
  llvm::SmallVector<int, 4> Edges;
  for (const auto &[Pred, Value] : Phi.Args) {
    if (Value.Size != Phi.Output.Size)
      return false;
    Edges.push_back(Pred);
  }
  std::sort(Edges.begin(), Edges.end());
  // Equality with the unique incoming edges also rejects duplicate arguments.
  return std::equal(Edges.begin(), Edges.end(), Incoming.begin());
}
} // namespace

bool hasCompleteOrdinaryPhiInputs(const MedBlock &Block, const PhiNode &Phi,
                                  const std::set<int> &Incoming) {
  return hasCompleteOrdinaryPredecessors(Block, Incoming) &&
         hasCompleteOrdinaryPhiArguments(Phi, Incoming);
}

namespace {
bool rewriteConstantInputs(MedFunc &Func, const auto &Find) {
  // Which constants pass through a width view.  Such a constant reaches the
  // arithmetic that reads it, but not:
  // - a call, which reads its argument registers as its convention or source
  //   signature binds them (an Objective-C message's `W2`);
  // - a copy or another view, which keeps the register chain a later reader
  //   folds;
  // - a shift or a multiplication: a shifted word reads as an int literal in
  //   C (`(uint32_t)(0 >> 32)`), and a scaled index keeps the selector of the
  //   jump table it addresses.
  bool Changed = false;
  auto Replace = [&](MedVar &Input, bool Numeric, bool KeepsViews) {
    if (Input.isConst())
      return;
    const auto *Definition = Find(Input);
    if (!Definition || Definition->State != Knowledge::Constant ||
        Definition->Output.Size != Input.Size ||
        (KeepsViews && Definition->FromView))
      return;
    Input = Definition->Value;
    if (Numeric && Input.Provenance == ConstantAddressProvenance::Unknown)
      Input.Provenance = ConstantAddressProvenance::Scalar;
    Changed = true;
  };
  for (auto &Block : Func.Blocks) {
    for (auto &Phi : Block.Phis)
      for (auto &[Predecessor, Value] : Phi.Args)
        Replace(Value, false, false);
    for (auto &Op : Block.Ops) {
      const bool KeepsViews =
          Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
          Op.Opcode == NdOp::INT_SEXT || Op.Opcode == NdOp::SUBBYTES ||
          Op.Opcode == NdOp::INT_LEFT || Op.Opcode == NdOp::INT_RIGHT ||
          Op.Opcode == NdOp::INT_ASHR || Op.Opcode == NdOp::INT_MULT;
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (canPropagateConstantToOperand(Op.Opcode, I))
          Replace(Op.Inputs[I], isNumericConstantOperand(Op.Opcode, I),
                  KeepsViews);
    }
  }
  return Changed;
}

/// Solves the constants that copies, width views and complete PHIs carry
/// through \p Func. With \p Report it names each value that holds one and
/// changes nothing; otherwise it replaces the operands of \p Rewrite, which
/// is \p Func, that read one, and returns whether any changed.
///
/// Replacement leaves a function that exceptions cross as it is. A report
/// still names what its copies carry, and its PHIs outside the blocks an
/// exception enters: a value has one definition wherever control goes, and
/// such a PHI has every value that reaches it among its arguments.
bool solveInvariantConstants(
    const MedFunc &Func, MedFunc *Rewrite,
    llvm::function_ref<void(const MedVar &, const MedVar &)> Report) {
  if (Func.Blocks.size() >
      ::neverd::limits::ir::kMedConstantPropagationMaxDefinitions)
    return false;
  size_t Budget = ::neverd::limits::ir::
      kMedConstantPropagationPropagateInvariantConstantsBudget;
  size_t Definitions = 0;
  bool HasLiteralInput = false;
  for (const auto &Block : Func.Blocks) {
    Definitions += Block.Ops.size() + Block.Phis.size();
    if (Definitions >
            ::neverd::limits::ir::kMedConstantPropagationMaxDefinitions ||
        Block.Id < 0 ||
        (!Report &&
         (!Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty())))
      return false;
    for (const PhiNode &Phi : Block.Phis) {
      if (Phi.Args.size() > Budget)
        return false;
      Budget -= Phi.Args.size();
      if (!HasLiteralInput)
        HasLiteralInput = llvm::any_of(
            Phi.Args, [](const auto &Arg) { return Arg.second.isConst(); });
    }
    if (!HasLiteralInput)
      HasLiteralInput = llvm::any_of(Block.Ops, [](const MedOp &Op) {
        return Op.NumInputs && Op.Inputs[0].isConst() &&
               transportsConstantInput(Op);
      });
    if (Block.Succs.size() > Budget)
      return false;
    Budget -= Block.Succs.size();
  }
  // Without a literal input, copies, width views and PHIs can only forward
  // pending or varying values. No operand can change in this function.
  if (!HasLiteralInput)
    return false;
  // Validate every edge, but only PHIs need predecessor sets.
  llvm::SmallDenseMap<int, bool> HasPhis;
  for (const auto &Block : Func.Blocks)
    if (!HasPhis.try_emplace(Block.Id, !Block.Phis.empty()).second)
      return false;
  std::map<int, std::set<int>> Incoming;
  for (const auto &Block : Func.Blocks)
    for (int Successor : Block.Succs) {
      if (Successor < 0)
        return false;
      const auto Target = HasPhis.find(Successor);
      if (Target == HasPhis.end())
        return false;
      if (Target->second)
        Incoming[Successor].insert(Block.Id);
    }

  // Keep the large nodes outside the hash table: resizing the SSA index need
  // only move keys and positions, while node storage stays contiguous.
  llvm::DenseMap<Key, size_t, ConstantKeyInfo> DefinitionIndex;
  DefinitionIndex.reserve(Definitions);
  std::vector<ConstantNode> Nodes;
  Nodes.reserve(Definitions);
  auto Find = [&](const MedVar &Value) -> ConstantNode * {
    auto It = DefinitionIndex.find(key(Value));
    return It == DefinitionIndex.end() ? nullptr : &Nodes[It->second];
  };
  auto Add = [&](const MedVar &Output, ConstantInputs Inputs, bool Valid,
                 const MedOp *View = nullptr) {
    if (Output.isConst() || Output.Id < 0 || !Output.Size)
      return;
    auto [It, Inserted] =
        DefinitionIndex.try_emplace(key(Output), Nodes.size());
    if (Inserted)
      Nodes.emplace_back();
    auto &Node = Nodes[It->second];
    if (View)
      Node.View = View;
    if (!Inserted) {
      Node.State = Knowledge::Varying;
      Node.Inputs = {};
      return;
    }
    Node.Output = Output;
    Node.Inputs = Inputs;
    if (!Valid || Output.Size > 8 || Node.Inputs.size() == 0)
      Node.State = Knowledge::Varying;
  };
  for (const auto &Block : Func.Blocks) {
    if (!Block.Phis.empty()) {
      const auto &Predecessors = Incoming[Block.Id];
      // Every PHI in this block shares the same control-flow predecessors.
      // Prove that invariant once, then check each PHI's own arguments.
      const bool Complete =
          Block.ExceptionalPreds.empty() &&
          hasCompleteOrdinaryPredecessors(Block, Predecessors);
      for (const auto &Phi : Block.Phis) {
        // The dispatcher's entry brings a value no predecessor supplies.
        Add(Phi.Output, {.Phi = &Phi},
            Complete && hasCompleteOrdinaryPhiArguments(Phi, Predecessors));
      }
    }
    for (const auto &Op : Block.Ops) {
      if (Op.NumInputs > Op.Inputs.size())
        return false;
      const bool Tracked =
          transportsConstantInput(Op) && !isRuntimeConstant(Block, Op);
      Add(Op.Output, {.Single = Tracked ? &Op.Inputs[0] : nullptr}, Tracked,
          Tracked && Op.Opcode != NdOp::COPY ? &Op : nullptr);
    }
  }

  // The last node insertion is complete. The single-input links below
  // stay valid in both the forward walk and the fixed-point solver.
  auto InputDefinition = [&](const ConstantNode &Node, const MedVar &Input) {
    return Node.Inputs.Single ? Node.SingleDefinition : Find(Input);
  };
  auto Evaluate = [&](ConstantNode &Node) {
    if (Node.State == Knowledge::Varying)
      return true;
    Knowledge State = Knowledge::Pending;
    MedVar Value;
    for (size_t I = 0; I < Node.Inputs.size(); ++I) {
      const MedVar &Input = Node.Inputs[I];
      if (!Budget--)
        return false;
      if (!Node.View && Input.Size != Node.Output.Size) {
        State = Knowledge::Varying;
        break;
      }
      const MedVar *Constant = &Input;
      if (!Input.isConst()) {
        const auto *Definition = InputDefinition(Node, Input);
        if (!Definition || Definition->Output.Size != Input.Size ||
            Definition->State == Knowledge::Varying) {
          State = Knowledge::Varying;
          break;
        }
        if (Definition->State == Knowledge::Pending)
          continue;
        Constant = &Definition->Value;
      }
      const std::optional<MedVar> Viewed =
          Node.View ? medConstantView(*Node.View, *Constant) : *Constant;
      if (!Viewed || (State == Knowledge::Constant && Value != *Viewed)) {
        State = Knowledge::Varying;
        break;
      }
      State = Knowledge::Constant;
      Value = *Viewed;
    }
    if (Node.State == Knowledge::Constant && State == Knowledge::Constant &&
        Node.Value != Value)
      State = Knowledge::Varying;
    if (State == Node.State)
      return true;
    Node.State = State;
    Node.Value = Value;
    return true;
  };

  // Single-input definitions in dependency order settle in one walk.
  // Preserve the general solver's budget boundary. For such a graph the
  // initial input visit costs one, the queue can visit each node and its
  // input twice (its source changes at most once), and width propagation
  // visits each node and edge once. Reports still require sorted keys.
  constexpr size_t kMaxWorkPerNode = 1 + 2 * 2 + 2;
  bool Forward = !Report && Nodes.size() <= Budget / kMaxWorkPerNode;
  for (auto &Node : Nodes) {
    if (Node.Inputs.Phi) {
      Forward = false;
      continue;
    }
    if (Node.Inputs.Single && !Node.Inputs.Single->isConst()) {
      Node.SingleDefinition = Find(*Node.Inputs.Single);
      if (Node.SingleDefinition && Node.SingleDefinition > &Node)
        Forward = false;
    }
  }
  if (Forward) {
    for (auto &Node : Nodes) {
      // A register live-in can be defined by an identity copy of
      // itself. This one-input cycle has no seed.
      if (Node.SingleDefinition == &Node)
        Node.State = Knowledge::Varying;
      if (!Evaluate(Node))
        return false;
      Node.FromView = Node.View || (Node.SingleDefinition &&
                                    Node.SingleDefinition->FromView);
    }
    return rewriteConstantInputs(*Rewrite, Find);
  }

  // Preserve the ordered-map visitation order, including users and pending
  // cycles: it also determines when the existing shared budget is exhausted.
  std::vector<ConstantNode *> Ordered;
  Ordered.reserve(Nodes.size());
  for (auto &Node : Nodes)
    Ordered.push_back(&Node);
  std::sort(Ordered.begin(), Ordered.end(), [](const auto *A, const auto *B) {
    return key(A->Output) < key(B->Output);
  });
  std::deque<ConstantNode *> Work;
  auto Enqueue = [&](ConstantNode *Node) {
    if (!Node->Queued) {
      Node->Queued = true;
      Work.push_back(Node);
    }
  };
  for (auto *Item : Ordered) {
    auto &Node = *Item;
    for (size_t I = 0; I < Node.Inputs.size(); ++I) {
      const MedVar &Input = Node.Inputs[I];
      if (!Budget--)
        return false;
      if (!Input.isConst())
        if (auto *Definition = InputDefinition(Node, Input))
          Definition->Users.push_back(&Node);
    }
    Enqueue(&Node);
  }
  auto Drain = [&] {
    while (!Work.empty()) {
      if (!Budget--)
        return false;
      auto &Node = *Work.front();
      Work.pop_front();
      Node.Queued = false;
      const auto Old = Node.State;
      if (!Evaluate(Node))
        return false;
      if (Node.State == Old)
        continue;
      for (const auto &User : Node.Users)
        Enqueue(User);
    }
    return true;
  };
  if (!Drain())
    return false;
  // An unseeded cycle cannot contribute a defined value. Make every remaining
  // pending component opaque, then invalidate any provisional constants that
  // depended on it. No operand is changed before both fixed points converge.
  for (auto *Item : Ordered) {
    auto &Node = *Item;
    if (Node.State == Knowledge::Pending) {
      Node.State = Knowledge::Varying;
      for (const auto &User : Node.Users)
        Enqueue(User);
    }
  }
  if (!Drain())
    return false;
  if (Report) {
    for (const auto *Node : Ordered)
      if (Node->State == Knowledge::Constant)
        Report(Node->Output, Node->Value);
    return false;
  }

  // The value solver has drained Work. Reuse its dependency graph to visit
  // each reachable node and use edge once, including cycles and shared tails.
  // Rescanning every input would take quadratic work on a reverse-ID chain.
  for (auto *Node : Ordered) {
    if (Node->View) {
      Node->FromView = true;
      Work.push_back(Node);
    }
  }
  while (!Work.empty()) {
    if (!Budget--)
      return false;
    auto *Node = Work.front();
    Work.pop_front();
    for (auto *User : Node->Users) {
      if (!Budget--)
        return false;
      if (!User->FromView) {
        User->FromView = true;
        Work.push_back(User);
      }
    }
  }

  return rewriteConstantInputs(*Rewrite, Find);
}
} // namespace

bool isRuntimeConstant(const MedBlock &Block, const MedOp &Op) {
  return Block.Role == MedBlockRole::HandlerResume && Op.NumInputs == 1 &&
         Op.Inputs[0].isConst();
}

bool propagateInvariantConstants(MedFunc &Func) {
  return solveInvariantConstants(Func, &Func, nullptr);
}

void forEachInvariantConstant(
    const MedFunc &Func,
    llvm::function_ref<void(const MedVar &, const MedVar &)> Report) {
  solveInvariantConstants(Func, nullptr, Report);
}
} // namespace neverd
