//===- LLVMCValueAvailability.cpp - Final LLVM-C availability paths -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Describe the normalized LLVM function and the writer's actual flag
/// assignments to the shared availability proof. This never changes IR,
/// payload transport, or the guards of other observations.
//===----------------------------------------------------------------------===//

#include "LLVMCWriter.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/IR/Attributes.h"
#include "llvm/Support/ErrorHandling.h"

#include <utility>

namespace neverd {
namespace {

c_availability::Value identity(const llvm::Value *V) {
  return reinterpret_cast<c_availability::Value>(V);
}

struct BranchComparison {
  const llvm::ICmpInst *Compare;
  bool Inverted = false;
};

std::optional<BranchComparison> comparison(const llvm::Value *Condition) {
  const auto *Compare = llvm::dyn_cast<llvm::ICmpInst>(Condition);
  if (!Compare || !Compare->getOperand(0)->getType()->isIntegerTy())
    return std::nullopt;
  bool Inverted = false;
  while (Compare->isEquality()) {
    const llvm::Value *Boolean = Compare->getOperand(0);
    const llvm::Value *Constant = Compare->getOperand(1);
    if (llvm::isa<llvm::ConstantInt>(Boolean))
      std::swap(Boolean, Constant);
    const auto *Zero = llvm::dyn_cast<llvm::ConstantInt>(Constant);
    if (!Zero || !Zero->isZero())
      break;
    // Both zero- and sign-extension preserve the zero/nonzero distinction
    // of an i1 comparison. A truncated integer is not such a comparison.
    if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Boolean);
        Cast && llvm::isa<llvm::ZExtInst, llvm::SExtInst>(Cast) &&
        Cast->getSrcTy()->isIntegerTy(1))
      Boolean = Cast->getOperand(0);
    const auto *Inner = llvm::dyn_cast<llvm::ICmpInst>(Boolean);
    if (!Inner || !Inner->getOperand(0)->getType()->isIntegerTy())
      break;
    Inverted ^= Compare->getPredicate() == llvm::CmpInst::ICMP_EQ;
    Compare = Inner;
  }
  return BranchComparison{Compare, Inverted};
}

std::pair<const llvm::Value *, const llvm::Value *>
comparisonOperands(const llvm::ICmpInst &Compare) {
  const llvm::Value *Left = Compare.getOperand(0);
  const llvm::Value *Right = Compare.getOperand(1);
  if (Compare.isEquality()) {
    if (const auto *Zero = llvm::dyn_cast<llvm::ConstantInt>(Left);
        Zero && Zero->isZero())
      std::swap(Left, Right);
    const auto *Difference = llvm::dyn_cast<llvm::BinaryOperator>(Left);
    const auto *Zero = llvm::dyn_cast<llvm::ConstantInt>(Right);
    // For the exact bit width, sub/xor is zero iff its inputs are equal.
    // Do not peel truncations, extensions, freeze or other arithmetic: a
    // narrowed zero test, for example, can equate different whole words.
    if (Zero && Zero->isZero() && Difference &&
        (Difference->getOpcode() == llvm::Instruction::Sub ||
         Difference->getOpcode() == llvm::Instruction::Xor)) {
      Left = Difference->getOperand(0);
      Right = Difference->getOperand(1);
    }
  }
  return {Left, Right};
}

c_availability::Predicate edgePredicate(const BranchComparison &Branch,
                                        unsigned Successor) {
  using namespace c_availability;
  const auto *Compare = Branch.Compare;
  const auto Kind = bool(Successor) != Branch.Inverted
                        ? Compare->getInversePredicate()
                        : Compare->getPredicate();
  const auto [Left, Right] = comparisonOperands(*Compare);
  uint8_t Mask;
  switch (Kind) {
  case llvm::CmpInst::ICMP_EQ:
    Mask = Equal;
    break;
  case llvm::CmpInst::ICMP_NE:
    Mask = Less | Greater;
    break;
  case llvm::CmpInst::ICMP_ULT:
  case llvm::CmpInst::ICMP_SLT:
    Mask = Less;
    break;
  case llvm::CmpInst::ICMP_ULE:
  case llvm::CmpInst::ICMP_SLE:
    Mask = Less | Equal;
    break;
  case llvm::CmpInst::ICMP_UGT:
  case llvm::CmpInst::ICMP_SGT:
    Mask = Greater;
    break;
  case llvm::CmpInst::ICMP_UGE:
  case llvm::CmpInst::ICMP_SGE:
    Mask = Greater | Equal;
    break;
  default:
    llvm_unreachable("integer comparison predicate");
  }
  return Predicate{identity(Left), identity(Right),
                   Left->getType()->getIntegerBitWidth(), Mask,
                   llvm::CmpInst::isSigned(Kind)};
}

} // namespace

c_availability::Assignment
LLVMCWriter::deferredIncomingAssignment(const llvm::Instruction &Join,
                                        const llvm::Value *Incoming) const {
  using namespace c_availability;
  Assignment A;
  A.Destination = identity(&Join);
  if (isDeferredUnknownInput(Incoming)) {
    A.Availability = FlagWrite::Unknown;
    return A;
  }
  A.Source = identity(Incoming);
  A.CopyBits = Join.getType()->getIntegerBitWidth();
  A.Availability =
      DeferredUnknownFlags.count(Incoming) ? FlagWrite::Copy : FlagWrite::Known;
  return A;
}

std::optional<c_availability::Assignment>
LLVMCWriter::deferredInstructionAssignment(
    const llvm::Instruction &Inst) const {
  using namespace c_availability;
  if (!DeferredUnknownFlags.count(&Inst) || llvm::isa<llvm::PHINode>(Inst))
    return std::nullopt;
  Assignment A;
  A.Destination = identity(&Inst);
  // This is the conservative single-write transfer. Where the choice can
  // be modeled, buildAvailabilityFlow uses both incoming transfers instead.
  if (llvm::isa<llvm::SelectInst>(Inst) || isDeferredUnknownInput(&Inst)) {
    A.Availability = FlagWrite::Unknown;
    return A;
  }
  const auto *Source = deferredScalarSource(Inst);
  if (!Source || !DeferredUnknownFlags.count(Source))
    return std::nullopt;
  A.Source = identity(Source);
  // Casts and a literal XOR transfer availability. Neither proves the full
  // payload equal to its input for a later branch comparison.
  A.Availability = FlagWrite::Copy;
  return A;
}

void LLVMCWriter::buildAvailabilityFlow(const llvm::Function &Fn) {
  using namespace c_availability;
  Graph &Flow = AvailabilityFlow.emplace();
  Flow.Nodes.resize(Fn.size());
  llvm::DenseMap<const llvm::BasicBlock *, NodeIndex> Blocks;
  llvm::DenseMap<const llvm::Value *, BranchComparison> Comparisons;
  Blocks.reserve(Fn.size());
  size_t Index = 0;
  for (const auto &Block : Fn)
    Blocks[&Block] = Index++;

  // Index branch and select tests and the exact incoming assignments
  // through which predicates can travel. Ordinary computations kill facts
  // at their definition, even if their use is printed inline.
  llvm::DenseSet<const llvm::Value *> PredicateValues;
  llvm::SmallVector<const llvm::Value *> Pending;
  auto AddPredicateValue = [&](const llvm::Value *V) {
    if (PredicateValues.insert(V).second)
      Pending.push_back(V);
  };
  auto IndexTest = [&](const llvm::Value *Condition) {
    if (auto Test = comparison(Condition)) {
      const auto [Left, Right] = comparisonOperands(*Test->Compare);
      AddPredicateValue(Left);
      AddPredicateValue(Right);
      Comparisons.try_emplace(Condition, *Test);
    }
  };
  for (const auto &Block : Fn) {
    for (const auto &Inst : Block)
      if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(&Inst))
        IndexTest(Select->getCondition());
    if (const auto *Branch =
            llvm::dyn_cast<llvm::CondBrInst>(Block.getTerminator()))
      IndexTest(Branch->getCondition());
  }
  while (!Pending.empty()) {
    const auto *V = Pending.pop_back_val();
    if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(V))
      for (const auto &Incoming : Phi->incoming_values())
        AddPredicateValue(Incoming);
    if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(V);
        Select && DeferredUnknownFlags.count(V) &&
        Comparisons.contains(Select->getCondition())) {
      AddPredicateValue(Select->getTrueValue());
      AddPredicateValue(Select->getFalseValue());
    }
  }

  AvailabilityPoints.reserve(Fn.getInstructionCount());
  for (const auto &Block : Fn) {
    NodeIndex Tail = Blocks.lookup(&Block);
    // Detached analysis entries and exceptional/address-taken entries do
    // not inherit flags from an ordinary predecessor. Treating them as
    // fresh entries also keeps the proof conservative after EH layout.
    Flow.Nodes[Tail].Entry = &Block == &Fn.getEntryBlock() ||
                             llvm::pred_empty(&Block) || Block.isEHPad() ||
                             Block.hasAddressTaken();
    for (const auto &Inst : Block) {
      AvailabilityPoints[&Inst] = {Tail, Flow.Nodes[Tail].Assignments.size()};
      if (llvm::isa<llvm::IndirectBrInst, llvm::CallBrInst>(Inst))
        Flow.Complete = false;
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
          Call && Call->hasFnAttr(llvm::Attribute::ReturnsTwice))
        Flow.Complete = false;
      if (!Inst.getType()->isIntegerTy() || llvm::isa<llvm::PHINode>(Inst))
        continue;
      if (auto A = deferredInstructionAssignment(Inst)) {
        if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(&Inst)) {
          auto Test = Comparisons.find(Select->getCondition());
          if (Test != Comparisons.end()) {
            Tail = Flow.appendSelect(
                Tail, edgePredicate(Test->second, 0),
                deferredIncomingAssignment(Inst, Select->getTrueValue()),
                deferredIncomingAssignment(Inst, Select->getFalseValue()));
            continue;
          }
        }
        Flow.Nodes[Tail].Assignments.push_back(*A);
      } else if (PredicateValues.contains(&Inst))
        // Even omitted or inlined SSA computations must kill predicates
        // from a later iteration before the backward walk crosses them.
        Flow.Nodes[Tail].Assignments.push_back(
            {identity(&Inst), std::nullopt, 0, FlagWrite::None});
    }
    const auto *Terminator = Block.getTerminator();
    for (unsigned I = 0; I != Terminator->getNumSuccessors(); ++I) {
      const auto *Successor = Terminator->getSuccessor(I);
      Edge E;
      E.Predecessor = Tail;
      if (const auto *Branch = llvm::dyn_cast<llvm::CondBrInst>(Terminator)) {
        const auto *Test = Branch->getCondition();
        if (auto At = Comparisons.find(Test); At != Comparisons.end())
          E.Condition = edgePredicate(At->second, I);
        else if (auto *Select = llvm::dyn_cast<llvm::SelectInst>(Test)) {
          // A constant arm cannot produce its opposite outcome. Only
          // that successor implies that the other arm was selected.
          if (auto At = Comparisons.find(Select->getCondition());
              At != Comparisons.end())
            for (unsigned Arm : {0u, 1u})
              if (auto *C = llvm::dyn_cast<llvm::ConstantInt>(
                      Select->getOperand(1 + Arm));
                  C && C->isOne() == bool(I))
                E.Condition = edgePredicate(At->second, 1 - Arm);
        }
      }
      for (const auto &Phi : Successor->phis()) {
        if (!Phi.getType()->isIntegerTy())
          continue;
        const auto *Incoming = Phi.getIncomingValueForBlock(&Block);
        if (DeferredUnknownFlags.count(&Phi))
          E.addCopy(deferredIncomingAssignment(Phi, Incoming));
        else if (PredicateValues.contains(&Phi))
          E.addCopy({identity(&Phi), identity(Incoming),
                     Phi.getType()->getIntegerBitWidth(), FlagWrite::None});
      }
      Flow.Nodes[Blocks.lookup(Successor)].Predecessors.push_back(std::move(E));
    }
  }
}

bool LLVMCWriter::deferredValueAvailable(const llvm::Value *Value) {
  if (!EmittingInstruction)
    return false;
  // On the ordinary path, a scalar store has already consumed its value
  // or stopped at the guard. Only reuse that observation for the exact
  // same argument in the same block, never for an expression cached at
  // its definition or for a call reached through an exceptional edge.
  if (LastObservedStore && LastObservedStore->getValueOperand() == Value &&
      LastObservedStore->getParent() == EmittingInstruction->getParent()) {
    const auto *Next = LastObservedStore->getNextNode();
    // Image-address projection can interpose an integer-to-pointer
    // round trip. The printer renders the guard at the first cast. No
    // other use or intervening instruction may share the cached text.
    if (const auto *Pointer = llvm::dyn_cast_or_null<llvm::IntToPtrInst>(Next);
        Pointer && Pointer == EmittingInstruction && Pointer->hasOneUse() &&
        Pointer->getOperand(0) == Value && !Pointer->getAddressSpace() &&
        Value->getType()->isIntegerTy(
            Pointer->getDataLayout().getPointerSizeInBits())) {
      const auto *Integer =
          llvm::dyn_cast_or_null<llvm::PtrToIntInst>(Pointer->getNextNode());
      if (Integer && Integer->hasOneUse() &&
          Integer->getOperand(0) == Pointer &&
          Integer->getType() == Value->getType()) {
        const auto *Call =
            llvm::dyn_cast_or_null<llvm::CallBase>(Integer->getNextNode());
        if (Call && Call->arg_size() == 1 && Call->getArgOperand(0) == Integer)
          return true;
      }
    }
    if (const auto *Load = llvm::dyn_cast_or_null<llvm::LoadInst>(Next);
        Load && isImportCalleeOnlyLoad(Load))
      Next = Next->getNextNode();
    if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(EmittingInstruction);
        Call && Next == Call && Call->arg_size() == 1 &&
        Call->getArgOperand(0) == Value)
      return true;
  }
  if (!AvailabilityFlow)
    buildAvailabilityFlow(*EmittingInstruction->getFunction());
  // Do not move a predicate back across a definition or an iteration.
  // Arm-dependent inline text is never placed in the shared expression cache.
  std::optional<c_availability::Predicate> Arm;
  if (EmittingSelect &&
      EmittingSelect->getParent() == EmittingInstruction->getParent())
    if (auto Test = comparison(EmittingSelect->getCondition());
        Test &&
        (Test->Compare->getParent() != EmittingInstruction->getParent() ||
         Test->Compare->comesBefore(EmittingInstruction)))
      Arm = edgePredicate(*Test, !EmittingTrueArm);
  const auto At = AvailabilityPoints.find(EmittingInstruction);
  return At != AvailabilityPoints.end() &&
         c_availability::availableBefore(*AvailabilityFlow, At->second,
                                         identity(Value), Arm);
}

} // namespace neverd
